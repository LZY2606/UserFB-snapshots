// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package gcc

import (
	"errors"
	"sync"
	"testing"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/interceptor/internal/cc"
	"github.com/pion/interceptor/task_support/taskcheck"
	"github.com/pion/logging"
	"github.com/pion/rtcp"
	"github.com/pion/rtp"
	"github.com/stretchr/testify/require"
)

const taskTWCCExtID uint8 = 1

// taskClock is a mutex-protected manual clock used to make timing-dependent
// control decisions deterministic.
type taskClock struct {
	mu sync.Mutex
	t  time.Time
}

func newTaskClock(t time.Time) *taskClock {
	return &taskClock{t: t}
}

func (c *taskClock) now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()

	return c.t
}

func (c *taskClock) set(t time.Time) {
	c.mu.Lock()
	defer c.mu.Unlock()

	c.t = t
}

func (c *taskClock) advance(d time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()

	c.t = c.t.Add(d)
}

// taskMemWrite records one successful underlying writer call.
type taskMemWrite struct {
	seq  uint16
	ssrc uint32
	wire int
}

// taskMemWriter is an in-memory RTPWriter that returns the real wire length on
// success and can be configured to fail or return a short write.
type taskMemWriter struct {
	mu      sync.Mutex
	writes  []taskMemWrite
	fail    bool
	short   bool
	onWrite func(header *rtp.Header, payload []byte)
}

var errTaskMemWriterFailed = errors.New("task memory writer failure")

func (w *taskMemWriter) Write(header *rtp.Header, payload []byte, _ interceptor.Attributes) (int, error) {
	wireLength := header.MarshalSize() + len(payload)
	if w.onWrite != nil {
		// Invoked while the SendSideBWE phase lock is NOT held: the phase
		// snapshot was taken before entering this writer.
		w.onWrite(header, payload)
	}

	w.mu.Lock()
	defer w.mu.Unlock()

	if w.fail {
		return 0, errTaskMemWriterFailed
	}

	n := wireLength
	if w.short {
		n = wireLength - 1
	}
	w.writes = append(w.writes, taskMemWrite{seq: header.SequenceNumber, ssrc: header.SSRC, wire: wireLength})

	return n, nil
}

func (w *taskMemWriter) recorded() []taskMemWrite {
	w.mu.Lock()
	defer w.mu.Unlock()

	out := make([]taskMemWrite, len(w.writes))
	copy(out, w.writes)

	return out
}

func taskTCCStreamInfo() *interceptor.StreamInfo {
	return &interceptor.StreamInfo{
		SSRC:                1,
		RTPHeaderExtensions: []interceptor.RTPHeaderExtension{{URI: transportCCURI, ID: int(taskTWCCExtID)}},
	}
}

func taskRFCStreamInfo(ssrc uint32) *interceptor.StreamInfo {
	return &interceptor.StreamInfo{SSRC: ssrc}
}

func taskNewBWE(t *testing.T, clk *taskClock, writer interceptor.RTPWriter, opts ...Option) *SendSideBWE {
	t.Helper()
	allOpts := []Option{
		SendSideBWEPacer(NewNoOpPacer()),
		SendSideBWENow(clk.now),
	}
	allOpts = append(allOpts, opts...)
	bwe, err := NewSendSideBWE(allOpts...)
	require.NoError(t, err)
	t.Cleanup(func() { _ = bwe.Close() })

	return bwe
}

// taskSendTCC writes one RTP packet carrying a TWCC transport sequence.
func taskSendTCC(c *taskcheck.C, writer interceptor.RTPWriter, seq uint16, payloadSize int) {
	header := &rtp.Header{SSRC: 1, SequenceNumber: seq, PayloadType: 100}
	ext, err := (&rtp.TransportCCExtension{TransportSequence: seq}).Marshal()
	if err != nil {
		c.Check(false, "marshal TWCC extension for seq %d: %v", seq, err)

		return
	}
	if err := header.SetExtension(taskTWCCExtID, ext); err != nil {
		c.Check(false, "set TWCC extension for seq %d: %v", seq, err)

		return
	}
	n, err := writer.Write(header, make([]byte, payloadSize), nil)
	if err != nil {
		c.Check(false, "write TWCC packet seq %d: %v", seq, err)

		return
	}
	c.Check(n == header.MarshalSize()+payloadSize, "TWCC seq %d returned wire length %d, want %d", seq, n, header.MarshalSize()+payloadSize)
}

// taskSendRTP writes one plain RTP packet (RFC 8888 attribution uses RTP seq).
func taskSendRTP(c *taskcheck.C, writer interceptor.RTPWriter, ssrc uint32, seq uint16, payloadSize int) {
	header := &rtp.Header{SSRC: ssrc, SequenceNumber: seq, PayloadType: 100}
	n, err := writer.Write(header, make([]byte, payloadSize), nil)
	if err != nil {
		c.Check(false, "write RTP packet ssrc %d seq %d: %v", ssrc, seq, err)

		return
	}
	c.Check(n == header.MarshalSize()+payloadSize, "RTP ssrc %d seq %d returned wire length %d, want %d", ssrc, seq, n, header.MarshalSize()+payloadSize)
}

// taskRoundTripRTCP marshals and unmarshals a real RTCP packet so the tests
// exercise the wire encoding of both feedback formats.
func taskRoundTripRTCP(t *testing.T, pkt rtcp.Packet) []rtcp.Packet {
	t.Helper()
	raw, err := pkt.Marshal()
	require.NoError(t, err)
	pkts, err := rtcp.Unmarshal(raw)
	require.NoError(t, err)
	require.NotEmpty(t, pkts)

	return pkts
}

// taskTWCCRun builds a TWCC feedback packet with one run-length chunk and
// round-trips it through Marshal/Unmarshal. Delta values are in microseconds
// and should be multiples of the 250us wire scale factor.
func taskTWCCRun(t *testing.T, base uint16, reference uint32, count int, symbol uint16, deltaUs int64) []rtcp.Packet {
	t.Helper()
	var deltas []*rtcp.RecvDelta
	if symbol == rtcp.TypeTCCPacketReceivedSmallDelta || symbol == rtcp.TypeTCCPacketReceivedLargeDelta {
		deltaType := symbol
		if deltaUs > 65535*250 {
			deltaType = rtcp.TypeTCCPacketReceivedLargeDelta
		}
		for range count {
			deltas = append(deltas, &rtcp.RecvDelta{Type: deltaType, Delta: deltaUs})
		}
	}
	fb := &rtcp.TransportLayerCC{
		SenderSSRC:         0x42424242,
		MediaSSRC:          1,
		BaseSequenceNumber: base,
		PacketStatusCount:  uint16(count),
		ReferenceTime:      reference,
		PacketChunks: []rtcp.PacketStatusChunk{&rtcp.RunLengthChunk{
			Type:               rtcp.TypeTCCRunLengthChunk,
			PacketStatusSymbol: symbol,
			RunLength:          uint16(count),
		}},
		RecvDeltas: deltas,
	}
	fb.Header = rtcp.Header{
		Count:  rtcp.FormatTCC,
		Type:   rtcp.TypeTransportSpecificFeedback,
		Length: uint16(fb.MarshalSize()/4 - 1), //nolint:gosec // test packets are small
	}

	return taskRoundTripRTCP(t, fb)
}

// taskTWCCRunSpec describes one run-length chunk in a TWCC feedback packet.
type taskTWCCRunSpec struct {
	count   int
	symbol  uint16
	deltaUs int64
}

// taskTWCCMultiRun builds a TWCC feedback packet containing several
// run-length chunks and round-trips it through Marshal/Unmarshal.
func taskTWCCMultiRun(t *testing.T, base uint16, reference uint32, runs []taskTWCCRunSpec) []rtcp.Packet {
	t.Helper()
	total := 0
	chunks := make([]rtcp.PacketStatusChunk, 0, len(runs))
	var deltas []*rtcp.RecvDelta
	for _, run := range runs {
		total += run.count
		chunks = append(chunks, &rtcp.RunLengthChunk{
			Type:               rtcp.TypeTCCRunLengthChunk,
			PacketStatusSymbol: run.symbol,
			RunLength:          uint16(run.count), //nolint:gosec // test runs are small
		})
		if run.symbol == rtcp.TypeTCCPacketReceivedSmallDelta || run.symbol == rtcp.TypeTCCPacketReceivedLargeDelta {
			deltaType := run.symbol
			if run.deltaUs > 65535*250 {
				deltaType = rtcp.TypeTCCPacketReceivedLargeDelta
			}
			for range run.count {
				deltas = append(deltas, &rtcp.RecvDelta{Type: deltaType, Delta: run.deltaUs})
			}
		}
	}
	fb := &rtcp.TransportLayerCC{
		SenderSSRC:         0x42424242,
		MediaSSRC:          1,
		BaseSequenceNumber: base,
		PacketStatusCount:  uint16(total),
		ReferenceTime:      reference,
		PacketChunks:       chunks,
		RecvDeltas:         deltas,
	}
	fb.Header = rtcp.Header{
		Count:  rtcp.FormatTCC,
		Type:   rtcp.TypeTransportSpecificFeedback,
		Length: uint16(fb.MarshalSize()/4 - 1), //nolint:gosec // test packets are small
	}

	return taskRoundTripRTCP(t, fb)
}

// taskRFC8888 builds an RFC 8888 congestion-control feedback report and
// round-trips it through Marshal/Unmarshal.
func taskRFC8888(t *testing.T, mediaSSRC uint32, begin uint16, metrics []rtcp.CCFeedbackMetricBlock, reportTimestamp uint32) []rtcp.Packet {
	t.Helper()
	fb := &rtcp.CCFeedbackReport{
		SenderSSRC:      0x42424242,
		ReportTimestamp: reportTimestamp,
		ReportBlocks: []rtcp.CCFeedbackReportBlock{{
			MediaSSRC:     mediaSSRC,
			BeginSequence: begin,
			MetricBlocks:  metrics,
		}},
	}

	return taskRoundTripRTCP(t, fb)
}

func taskReceivedMetric(offset uint16) rtcp.CCFeedbackMetricBlock {
	return rtcp.CCFeedbackMetricBlock{Received: true, ECN: rtcp.ECNNonECT, ArrivalTimeOffset: offset}
}

func taskAppEpoch(bwe *SendSideBWE) uint64 {
	bwe.app.lock.RLock()
	defer bwe.app.lock.RUnlock()

	return bwe.app.epoch
}

// taskUpdateHook wraps the delay controller's terminal update callback with a
// buffered observation channel and an optional gate that blocks the pipeline
// goroutine inside the callback. It provides explicit barriers instead of
// sleeping to guess goroutine progress.
type taskUpdateHook struct {
	orig    func(DelayStats)
	updates chan DelayStats

	mu      sync.Mutex
	gated   bool
	entered chan DelayStats
	release chan struct{}
	done    chan struct{}
}

func newTaskUpdateHook(bwe *SendSideBWE) *taskUpdateHook {
	h := &taskUpdateHook{updates: make(chan DelayStats, 256)}
	h.orig = bwe.onDelayUpdate
	bwe.delayController.onUpdateCallback = h.onUpdate

	return h
}

func (h *taskUpdateHook) onUpdate(ds DelayStats) {
	h.mu.Lock()
	gated := h.gated
	entered := h.entered
	release := h.release
	done := h.done
	h.mu.Unlock()

	if gated {
		select {
		case entered <- ds:
		default:
		}
		<-release
		h.orig(ds)
		h.updates <- ds
		close(done)

		return
	}

	h.orig(ds)
	h.updates <- ds
}

// armGate makes the next terminal update block until the returned release
// channel is closed. The returned entered channel receives the tagged update
// and done is closed after the wrapped merge callback completes.
func (h *taskUpdateHook) armGate() (entered <-chan DelayStats, release chan struct{}, done <-chan struct{}) {
	e := make(chan DelayStats, 1)
	r := make(chan struct{})
	d := make(chan struct{})
	h.mu.Lock()
	h.gated = true
	h.entered = e
	h.release = r
	h.done = d
	h.mu.Unlock()

	return e, r, d
}

func (h *taskUpdateHook) disarm() {
	h.mu.Lock()
	h.gated = false
	h.mu.Unlock()
}

func (h *taskUpdateHook) waitUpdate(c *taskcheck.C, timeout time.Duration, label string) DelayStats {
	select {
	case ds := <-h.updates:
		return ds
	case <-time.After(timeout):
		c.Check(false, "%s: timed out waiting for a control update barrier", label)

		return DelayStats{}
	}
}

// collectUntil drains terminal updates until pred matches one or the timeout
// (a failure bound, not a progress guess). It returns all updates observed.
func (h *taskUpdateHook) collectUntil(
	c *taskcheck.C, timeout time.Duration, pred func(DelayStats) bool, label string,
) []DelayStats {
	deadline := time.Now().Add(timeout)
	var observed []DelayStats
	for {
		remaining := time.Until(deadline)
		if remaining <= 0 {
			c.Check(false, "%s: timed out waiting for a matching control update (observed %d)", label, len(observed))

			return observed
		}
		select {
		case ds := <-h.updates:
			observed = append(observed, ds)
			if pred(ds) {
				return observed
			}
		case <-time.After(remaining):
			c.Check(false, "%s: barrier timeout (observed %d)", label, len(observed))

			return observed
		}
	}
}

// taskRunRecipeRounds sends and feeds recipe rounds [start, start+count).
func taskRunRecipeRounds(
	t *testing.T, c *taskcheck.C, bwe *SendSideBWE, writer interceptor.RTPWriter, clk *taskClock, start, count int,
) {
	t.Helper()
	for round := start; round < start+count; round++ {
		taskSendRecipeRound(c, writer, clk, round)
		taskFeedRecipeRound(t, c, bwe, clk, round)
	}
}

// taskRecipeBase is the manual-clock origin for the deterministic control
// recipe. Each recipe round sends 8 packets whose departure anchors are spaced
// 64ms apart with 2ms intra-round steps, while the TWCC arrival timeline uses
// a 64ms reference step and 2.5ms deltas, producing near-zero delay variation
// and normal usage so the rate controller takes its increase branch.
var taskRecipeBase = time.Unix(1_700_000_000, 0)

const taskRecipePackets = 8

func taskSendRecipeRound(c *taskcheck.C, writer interceptor.RTPWriter, clk *taskClock, round int) {
	for i := 0; i < taskRecipePackets; i++ {
		sendAt := taskRecipeBase.
			Add(time.Duration(round) * 64 * time.Millisecond).
			Add(time.Duration(i+1) * 2 * time.Millisecond)
		clk.set(sendAt)
		seq := uint16(round*taskRecipePackets + i) //nolint:gosec // small test rounds
		taskSendTCC(c, writer, seq, 100)
	}
}

func taskFeedRecipeRound(t *testing.T, c *taskcheck.C, bwe *SendSideBWE, clk *taskClock, round int) {
	t.Helper()
	// Advance the shared clock to the feedback/control instant, one second per
	// round, so the rate controller's increase timing compounds deterministically.
	clk.set(taskRecipeBase.Add(time.Duration(round)*1000*time.Millisecond + 500*time.Millisecond))
	pkts := taskTWCCRun(t, uint16(round*taskRecipePackets), uint32(round), taskRecipePackets,
		rtcp.TypeTCCPacketReceivedSmallDelta, 2500)
	c.Check(bwe.WriteRTCP(pkts, nil) == nil, "recipe round %d WriteRTCP", round)
}

// TestApplicationAttribution verifies phase attribution through the send
// history and both RTCP formats, plus failure/short-write exclusion,
// callback-time switching, late/duplicate/overlapping feedback, lost-then-
// recovered dedup and sequence wrap-around.
func TestApplicationAttribution(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		clk := newTaskClock(taskRecipeBase)
		mem := &taskMemWriter{}
		bwe := taskNewBWE(t, clk, mem)
		rtpWriter := bwe.AddStream(taskTCCStreamInfo(), mem)

		c.Check(!bwe.ApplicationLimited(), "default application state must be unrestricted")
		c.Check(taskAppEpoch(bwe) == 0, "default phase epoch must be 0")

		// --- Mixed phases across one TWCC feedback report -------------------
		for seq := uint16(0); seq < 4; seq++ {
			taskSendTCC(c, rtpWriter, seq, 100)
		}
		c.Check(bwe.SetApplicationLimited(true) == nil, "enable application limited")
		c.Check(bwe.ApplicationLimited(), "ApplicationLimited must report true")
		c.Check(taskAppEpoch(bwe) == 1, "first toggle must create epoch 1")
		c.Check(bwe.SetApplicationLimited(true) == nil, "repeated same value is a no-op")
		c.Check(taskAppEpoch(bwe) == 1, "same value must not create a new phase")
		for seq := uint16(4); seq < 8; seq++ {
			taskSendTCC(c, rtpWriter, seq, 100)
		}
		c.Check(bwe.SetApplicationLimited(false) == nil, "disable application limited")
		c.Check(!bwe.ApplicationLimited(), "ApplicationLimited must report false")
		c.Check(taskAppEpoch(bwe) == 2, "toggle back must create a new epoch")
		for seq := uint16(8); seq < 12; seq++ {
			taskSendTCC(c, rtpWriter, seq, 100)
		}

		twccPkts := taskTWCCRun(t, 0, 0, 12, rtcp.TypeTCCPacketReceivedSmallDelta, 2500)
		c.Check(bwe.WriteRTCP(twccPkts, nil) == nil, "mixed-phase TWCC feedback")

		wantPhase := func(seq uint16) cc.ApplicationPhase {
			switch {
			case seq < 4:
				return cc.ApplicationPhase{Limited: false, Epoch: 0}
			case seq < 8:
				return cc.ApplicationPhase{Limited: true, Epoch: 1}
			default:
				return cc.ApplicationPhase{Limited: false, Epoch: 2}
			}
		}
		for seq := uint16(0); seq < 12; seq++ {
			phase, lossClaimed, delayClaimed, ok := bwe.feedbackAdapter.SentPacketState(0, seq)
			c.Check(ok, "TWCC seq %d must be in send history", seq)
			c.Check(phase.Equal(wantPhase(seq)), "TWCC seq %d phase = %+v, want %+v", seq, phase, wantPhase(seq))
			c.Check(lossClaimed && delayClaimed, "TWCC seq %d received first report must claim both samples", seq)
		}

		// --- Mixed phases across one RFC 8888 feedback report --------------
		rfcWriter := bwe.AddStream(taskRFCStreamInfo(2), mem)
		taskSendRTP(c, rfcWriter, 2, 98, 100)
		taskSendRTP(c, rfcWriter, 2, 99, 100)
		c.Check(bwe.SetApplicationLimited(true) == nil, "enable limited for RFC phase")
		c.Check(taskAppEpoch(bwe) == 3, "RFC limited toggle must create epoch 3")
		taskSendRTP(c, rfcWriter, 2, 100, 100)
		taskSendRTP(c, rfcWriter, 2, 101, 100)
		c.Check(bwe.SetApplicationLimited(false) == nil, "disable limited for RFC phase")
		c.Check(taskAppEpoch(bwe) == 4, "RFC unrestricted toggle must create epoch 4")
		taskSendRTP(c, rfcWriter, 2, 102, 100)
		taskSendRTP(c, rfcWriter, 2, 103, 100)

		metrics := []rtcp.CCFeedbackMetricBlock{
			taskReceivedMetric(100), taskReceivedMetric(100),
			taskReceivedMetric(100), taskReceivedMetric(100),
			taskReceivedMetric(100), taskReceivedMetric(100),
		}
		rfcPkts := taskRFC8888(t, 2, 98, metrics, 0x00000001)
		c.Check(bwe.WriteRTCP(rfcPkts, nil) == nil, "mixed-phase RFC8888 feedback")
		rfcWant := map[uint16]cc.ApplicationPhase{
			98:  {Limited: false, Epoch: 2},
			99:  {Limited: false, Epoch: 2},
			100: {Limited: true, Epoch: 3},
			101: {Limited: true, Epoch: 3},
			102: {Limited: false, Epoch: 4},
			103: {Limited: false, Epoch: 4},
		}
		for seq, want := range rfcWant {
			phase, lossClaimed, delayClaimed, ok := bwe.feedbackAdapter.SentPacketState(2, seq)
			c.Check(ok, "RFC8888 seq %d must be in send history", seq)
			c.Check(phase.Equal(want), "RFC8888 seq %d phase = %+v, want %+v", seq, phase, want)
			c.Check(lossClaimed && delayClaimed, "RFC8888 seq %d received report must claim both samples", seq)
		}

		// --- Failed and short writes never become samples -------------------
		badMem := &taskMemWriter{fail: true}
		badBWE := taskNewBWE(t, newTaskClock(taskRecipeBase), badMem)
		badWriter := badBWE.AddStream(taskTCCStreamInfo(), badMem)
		_, err := badWriter.Write(&rtp.Header{SSRC: 1, SequenceNumber: 0}, make([]byte, 100), nil)
		c.Check(err != nil, "failing writer must return an error")
		_, _, _, ok := badBWE.feedbackAdapter.SentPacketState(0, 0)
		c.Check(!ok, "failed write must not create send history")

		badMem.fail = false
		badMem.short = true
		_, err = badWriter.Write(&rtp.Header{SSRC: 1, SequenceNumber: 1}, make([]byte, 100), nil)
		c.Check(err != nil, "short write must surface an error")
		_, _, _, ok = badBWE.feedbackAdapter.SentPacketState(0, 1)
		c.Check(!ok, "short write must not create send history")

		badMem.short = false
		taskSendTCC(c, badWriter, 2, 100)
		_, _, _, ok = badBWE.feedbackAdapter.SentPacketState(0, 2)
		c.Check(ok, "exact-length successful write must create send history")

		// --- A switch inside the writer callback cannot move the packet ------
		cbMem := &taskMemWriter{}
		cbBWE := taskNewBWE(t, newTaskClock(taskRecipeBase), cbMem)
		cbWriter := cbBWE.AddStream(taskTCCStreamInfo(), cbMem)
		var seenWhileWriting bool
		cbMem.onWrite = func(_ *rtp.Header, _ []byte) {
			seenWhileWriting = cbBWE.ApplicationLimited()
			_ = cbBWE.SetApplicationLimited(true)
		}
		taskSendTCC(c, cbWriter, 0, 100)
		c.Check(!seenWhileWriting, "application state queryable from writer callback before switching")
		phase, _, _, ok := cbBWE.feedbackAdapter.SentPacketState(0, 0)
		c.Check(ok, "callback-switch packet must be recorded")
		c.Check(phase.Equal(cc.ApplicationPhase{Limited: false, Epoch: 0}),
			"packet switched during its own writer call keeps the pre-writer snapshot, got %+v", phase)
		c.Check(cbBWE.ApplicationLimited(), "callback switch must take effect after the packet snapshot")

		c.Check(cbBWE.SetApplicationLimited(false) == nil, "clear callback-test limited state")
		cbMem.onWrite = func(_ *rtp.Header, _ []byte) { _ = cbBWE.SetApplicationLimited(true) }
		taskSendTCC(c, cbWriter, 1, 100)
		phase, _, _, ok = cbBWE.feedbackAdapter.SentPacketState(0, 1)
		c.Check(ok, "second callback-switch packet must be recorded")
		c.Check(phase.Equal(cc.ApplicationPhase{Limited: false, Epoch: 2}),
			"second packet keeps the phase active before its writer started, got %+v", phase)

		// --- Late loss, later recovery, duplicate and overlapping feedback ---
		dedupMem := &taskMemWriter{}
		dedupBWE := taskNewBWE(t, newTaskClock(taskRecipeBase), dedupMem)
		dedupWriter := dedupBWE.AddStream(taskTCCStreamInfo(), dedupMem)
		for seq := uint16(200); seq < 204; seq++ {
			taskSendTCC(c, dedupWriter, seq, 100)
		}

		lost := taskTWCCRun(t, 200, 10, 2, rtcp.TypeTCCPacketNotReceived, 0)
		c.Check(dedupBWE.WriteRTCP(lost, nil) == nil, "initial loss feedback")
		for seq := uint16(200); seq < 202; seq++ {
			_, lossClaimed, delayClaimed, ok := dedupBWE.feedbackAdapter.SentPacketState(0, seq)
			c.Check(ok, "lost seq %d history exists", seq)
			c.Check(lossClaimed && !delayClaimed, "first loss observation of seq %d claims loss only", seq)
		}
		for seq := uint16(202); seq < 204; seq++ {
			_, lossClaimed, delayClaimed, ok := dedupBWE.feedbackAdapter.SentPacketState(0, seq)
			c.Check(ok && !lossClaimed && !delayClaimed, "untouched seq %d has no claims", seq)
		}

		recovered := taskTWCCRun(t, 200, 11, 2, rtcp.TypeTCCPacketReceivedSmallDelta, 2500)
		c.Check(dedupBWE.WriteRTCP(recovered, nil) == nil, "late recovery feedback")
		for seq := uint16(200); seq < 202; seq++ {
			_, lossClaimed, delayClaimed, ok := dedupBWE.feedbackAdapter.SentPacketState(0, seq)
			c.Check(ok && lossClaimed && delayClaimed,
				"recovered seq %d keeps its single loss sample and gains one delay sample", seq)
		}

		duplicate := taskTWCCRun(t, 200, 12, 2, rtcp.TypeTCCPacketReceivedSmallDelta, 2500)
		c.Check(dedupBWE.WriteRTCP(duplicate, nil) == nil, "duplicate feedback")
		// Directly ask the adapter to partition the same acknowledgments again:
		// both controllers must receive nothing further for these packets.
		againLoss, againDelay := dedupBWE.feedbackAdapter.ClaimSamples([]cc.Acknowledgment{
			{SequenceNumber: 200, SSRC: 0, Arrival: taskRecipeBase},
			{SequenceNumber: 201, SSRC: 0, Arrival: taskRecipeBase},
		})
		c.Check(len(againLoss) == 0 && len(againDelay) == 0, "duplicate feedback must not produce new samples")

		overlap := taskTWCCRun(t, 201, 13, 2, rtcp.TypeTCCPacketReceivedSmallDelta, 2500)
		c.Check(dedupBWE.WriteRTCP(overlap, nil) == nil, "overlapping feedback spanning old and new seq")
		_, loss201, delay201, ok := dedupBWE.feedbackAdapter.SentPacketState(0, 201)
		c.Check(ok && loss201 && delay201, "overlapping report does not double-claim seq 201")
		_, loss202, delay202, ok := dedupBWE.feedbackAdapter.SentPacketState(0, 202)
		c.Check(ok && loss202 && delay202, "overlapping report claims newly seen seq 202 once")

		unknown := taskTWCCRun(t, 9999, 14, 1, rtcp.TypeTCCPacketReceivedSmallDelta, 2500)
		c.Check(dedupBWE.WriteRTCP(unknown, nil) == nil, "feedback for unsent sequence is tolerated")
		_, _, _, ok = dedupBWE.feedbackAdapter.SentPacketState(0, 9999)
		c.Check(!ok, "unsent sequence must never enter send history or produce samples")

		// --- Double sequence wrap-around with phase retention ---------------
		wrapMem := &taskMemWriter{}
		wrapBWE := taskNewBWE(t, newTaskClock(taskRecipeBase), wrapMem)
		wrapWriter := wrapBWE.AddStream(taskTCCStreamInfo(), wrapMem)
		taskSendTCC(c, wrapWriter, 65534, 100)
		taskSendTCC(c, wrapWriter, 65535, 100)
		c.Check(wrapBWE.SetApplicationLimited(true) == nil, "limited phase before wrap seqs")
		taskSendTCC(c, wrapWriter, 0, 100)
		taskSendTCC(c, wrapWriter, 1, 100)

		wrapPkts := taskTWCCMultiRun(t, 65534, 20, []taskTWCCRunSpec{
			{count: 2, symbol: rtcp.TypeTCCPacketReceivedSmallDelta, deltaUs: 2500}, // 65534, 65535
			{count: 1, symbol: rtcp.TypeTCCPacketReceivedSmallDelta, deltaUs: 2500}, // 0 (wrap)
			{count: 1, symbol: rtcp.TypeTCCPacketNotReceived},                       // 1
		})
		c.Check(wrapBWE.WriteRTCP(wrapPkts, nil) == nil, "double-wrap TWCC feedback")
		wrapWant := map[uint16]cc.ApplicationPhase{
			65534: {Limited: false, Epoch: 0},
			65535: {Limited: false, Epoch: 0},
			0:     {Limited: true, Epoch: 1},
			1:     {Limited: true, Epoch: 1},
		}
		for seq, want := range wrapWant {
			phase, _, _, ok := wrapBWE.feedbackAdapter.SentPacketState(0, seq)
			c.Check(ok, "wrapped TWCC seq %d mapped to history", seq)
			c.Check(phase.Equal(want), "wrapped TWCC seq %d keeps phase %+v, got %+v", seq, want, phase)
		}

		// RFC 8888 wrap on a second SSRC while toggling phases across the wrap.
		rfcWrapWriter := wrapBWE.AddStream(taskRFCStreamInfo(7), wrapMem)
		c.Check(wrapBWE.SetApplicationLimited(false) == nil, "unlimited phase for RFC wrap")
		taskSendRTP(c, rfcWrapWriter, 7, 65535, 100)
		taskSendRTP(c, rfcWrapWriter, 7, 0, 100)
		c.Check(wrapBWE.SetApplicationLimited(true) == nil, "limited phase for RFC wrap tail")
		taskSendRTP(c, rfcWrapWriter, 7, 1, 100)
		rfcWrapMetrics := []rtcp.CCFeedbackMetricBlock{
			taskReceivedMetric(100), taskReceivedMetric(100),
			{Received: false, ECN: rtcp.ECNNonECT},
		}
		rfcWrapPkts := taskRFC8888(t, 7, 65535, rfcWrapMetrics, 0x00000002)
		c.Check(wrapBWE.WriteRTCP(rfcWrapPkts, nil) == nil, "double-wrap RFC8888 feedback")
		rfcWrapWant := map[uint16]cc.ApplicationPhase{
			65535: {Limited: false, Epoch: 2},
			0:     {Limited: false, Epoch: 2},
			1:     {Limited: true, Epoch: 3},
		}
		for seq, want := range rfcWrapWant {
			phase, _, _, ok := wrapBWE.feedbackAdapter.SentPacketState(7, seq)
			c.Check(ok, "wrapped RFC seq %d mapped to history", seq)
			c.Check(phase.Equal(want), "wrapped RFC seq %d keeps phase %+v, got %+v", seq, want, phase)
		}
	})
}

// TestApplicationControl proves the phase gating rules with a manual clock:
// limited candidates only hold or decrease, unlimited samples grow again, and
// updates already queued in the async pipelines keep their send-time phase
// when the switch flips while the pipeline is blocked.
func TestApplicationControl(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		manual := newTaskClock(taskRecipeBase)
		logger := logging.NewDefaultLoggerFactory()

		// --- Delay candidate: deterministic controller-level rules ----------
		delayOut := make(chan DelayStats, 8)
		rc := newRateController(manual.now, 10_000, 5_000, 50_000_000, func(ds DelayStats) {
			delayOut <- ds
		})
		rc.onReceivedRate(100_000)
		rc.onDelayStats(DelayStats{Usage: usageNormal, Phase: cc.ApplicationPhase{}}) // init
		rc.onDelayStats(DelayStats{Usage: usageNormal, Phase: cc.ApplicationPhase{Limited: true, Epoch: 1}})
		ds := <-delayOut
		c.Check(ds.TargetBitrate == 10_000, "limited increase candidate must hold the 10000 target, got %d", ds.TargetBitrate)
		c.Check(ds.Phase.Limited && ds.Phase.Epoch == 1, "delay update retains its limited phase")

		rc.onReceivedRate(8_000)
		rc.onDelayStats(DelayStats{Usage: usageOver, Phase: cc.ApplicationPhase{Limited: true, Epoch: 1}})
		ds = <-delayOut
		c.Check(ds.TargetBitrate == 6_800, "limited overload decrease must execute (0.85*8000), got %d", ds.TargetBitrate)
		c.Check(ds.TargetBitrate < 10_000, "limited phase must allow a lowering candidate")

		// A fresh controller in the unlimited phase grows multiplicatively.
		rcUnlim := newRateController(manual.now, 10_000, 5_000, 50_000_000, func(ds DelayStats) {
			delayOut <- ds
		})
		rcUnlim.onReceivedRate(100_000)
		rcUnlim.onDelayStats(DelayStats{Usage: usageNormal}) // init
		rcUnlim.onDelayStats(DelayStats{Usage: usageNormal})
		ds = <-delayOut
		c.Check(ds.TargetBitrate == 10_800, "unlimited normal candidate grows by 1.08, got %d", ds.TargetBitrate)
		c.Check(!ds.Phase.Limited, "unlimited update phase is not limited")

		// A controller that already grew must not grow further on a limited
		// increase candidate; it holds its current target.
		rcHold := newRateController(manual.now, 10_000, 5_000, 50_000_000, func(ds DelayStats) {
			delayOut <- ds
		})
		rcHold.onReceivedRate(100_000)
		rcHold.onDelayStats(DelayStats{Usage: usageNormal}) // init
		rcHold.onDelayStats(DelayStats{Usage: usageNormal}) // 10800
		ds = <-delayOut
		require.Equal(t, 10_800, ds.TargetBitrate)
		rcHold.onDelayStats(DelayStats{Usage: usageNormal, Phase: cc.ApplicationPhase{Limited: true, Epoch: 2}})
		ds = <-delayOut
		c.Check(ds.TargetBitrate == 10_800, "limited increase after growth must hold at 10800, got %d", ds.TargetBitrate)

		// --- Loss candidate: same hold/decrease/grow rules -------------------
		loss := newLossBasedBWE(10_000, manual.now, logger)
		loss.minBitrate = 1
		loss.maxBitrate = 1_000_000
		unlimAcks := func() []cc.Acknowledgment {
			out := make([]cc.Acknowledgment, 8)
			for i := range out {
				out[i] = cc.Acknowledgment{SequenceNumber: uint16(i), Size: 120, Arrival: taskRecipeBase, Phase: cc.ApplicationPhase{}}
			}

			return out
		}
		limitedAcks := func(lost int) []cc.Acknowledgment {
			out := make([]cc.Acknowledgment, 8)
			for i := range out {
				ack := cc.Acknowledgment{SequenceNumber: uint16(100 + i), Size: 120, Phase: cc.ApplicationPhase{Limited: true, Epoch: 1}}
				if i >= 8-lost {
					ack.Arrival = time.Time{} // reported lost
				} else {
					ack.Arrival = taskRecipeBase
				}
				out[i] = ack
			}

			return out
		}

		manual.set(taskRecipeBase)
		loss.updateLossEstimate(unlimAcks())
		ls := loss.getEstimate(1_000_000)
		c.Check(ls.TargetBitrate == 10_500, "unlimited low-loss sample raises loss target to 10500, got %d", ls.TargetBitrate)

		manual.advance(300 * time.Millisecond)
		loss.updateLossEstimate(limitedAcks(0))
		ls = loss.getEstimate(1_000_000)
		c.Check(ls.TargetBitrate == 10_500, "limited low-loss sample must not raise loss target, got %d", ls.TargetBitrate)
		c.Check(ls.Phase.Limited, "loss stats retain the limited phase")

		manual.advance(300 * time.Millisecond)
		loss.updateLossEstimate(limitedAcks(5))
		ls = loss.getEstimate(1_000_000)
		c.Check(ls.TargetBitrate < 10_500, "limited high-loss sample must still decrease loss target, got %d", ls.TargetBitrate)
		droppedLossTarget := ls.TargetBitrate

		// Several unlimited zero-loss rounds let the EWMA loss estimate decay
		// below the increase threshold; the original loss math then raises the
		// target again, proving new unlimited samples can grow.
		for recovery := 0; recovery < 4; recovery++ {
			manual.advance(300 * time.Millisecond)
			loss.updateLossEstimate(unlimAcks())
		}
		ls = loss.getEstimate(1_000_000)
		c.Check(ls.TargetBitrate > droppedLossTarget, "new unlimited samples can grow loss target again, got %d after drop %d",
			ls.TargetBitrate, droppedLossTarget)

		// --- Clock option rejects nil ---------------------------------------
		_, err := NewSendSideBWE(SendSideBWENow(nil))
		c.Check(errors.Is(err, ErrSendSideBWENowNil), "SendSideBWENow(nil) must return ErrSendSideBWENowNil, got %v", err)

		// --- End-to-end async pipelines with a blocked gate ------------------
		gateClk := newTaskClock(taskRecipeBase)
		gateMem := &taskMemWriter{}
		gateBWE := taskNewBWE(t, gateClk, gateMem)
		gateWriter := gateBWE.AddStream(taskTCCStreamInfo(), gateMem)
		hook := newTaskUpdateHook(gateBWE)

		for round := 0; round < 4; round++ {
			taskSendRecipeRound(c, gateWriter, gateClk, round)
			taskFeedRecipeRound(t, c, gateBWE, gateClk, round)
		}
		prime := hook.waitUpdate(c, 3*time.Second, "prime control update")
		c.Check(prime.TargetBitrate > 10_000, "prime unlimited recipe must grow the delay candidate, got %d", prime.TargetBitrate)
		c.Check(!prime.Phase.Limited, "prime update belongs to the initial unlimited phase")
		c.Check(gateBWE.GetTargetBitrate() > 10_000,
			"merged target reflects prime growth, got %d", gateBWE.GetTargetBitrate())
		primeTarget := gateBWE.GetTargetBitrate()

		// Block the pipeline on the next terminal update, then switch the
		// application state while the old-phase update is in flight.
		entered, release, done := hook.armGate()
		taskSendRecipeRound(c, gateWriter, gateClk, 4)
		taskFeedRecipeRound(t, c, gateBWE, gateClk, 4)

		var held DelayStats
		select {
		case held = <-entered:
		case <-time.After(3 * time.Second):
			c.Check(false, "gated pipeline update was never reached")
			return
		}
		c.Check(!held.Phase.Limited && held.Phase.Epoch == 0,
			"queued update must keep the unlimited phase tagged at send time, got %+v", held.Phase)
		beforeRelease := gateBWE.GetTargetBitrate()
		c.Check(beforeRelease == primeTarget, "blocked update must not have merged yet, target %d vs prime %d", beforeRelease, primeTarget)

		c.Check(gateBWE.SetApplicationLimited(true) == nil, "switch to limited while pipeline is blocked")
		c.Check(gateBWE.ApplicationLimited(), "current state is limited")
		close(release)
		select {
		case <-done:
		case <-time.After(3 * time.Second):
			c.Check(false, "gated update did not finish after release")
			return
		}
		merged := hook.waitUpdate(c, 3*time.Second, "gated update merge")
		c.Check(merged.Phase.Equal(held.Phase), "released update retains its original phase")
		c.Check(gateBWE.GetTargetBitrate() == merged.TargetBitrate,
			"old unlimited update merges its growth even though the switch is now limited, target=%d candidate=%d",
			gateBWE.GetTargetBitrate(), merged.TargetBitrate)
		c.Check(merged.TargetBitrate > primeTarget, "old-phase candidate must still be allowed to grow, %d > %d", merged.TargetBitrate, primeTarget)
		hook.disarm()

		// --- Limited phase end-to-end: every tagged candidate holds --------
		// A fresh estimator starts directly in the limited phase and runs the
		// same real-RTCP recipe through both async pipelines. The phase-boundary
		// rules keep every arrival group and throughput window phase-homogeneous.
		limClk := newTaskClock(taskRecipeBase)
		limMem := &taskMemWriter{}
		limBWE := taskNewBWE(t, limClk, limMem)
		limWriter := limBWE.AddStream(taskTCCStreamInfo(), limMem)
		limHook := newTaskUpdateHook(limBWE)
		c.Check(limBWE.SetApplicationLimited(true) == nil, "limited-only scenario starts limited")
		taskRunRecipeRounds(t, c, limBWE, limWriter, limClk, 0, 6)
		limitedUpdates := limHook.collectUntil(c, 5*time.Second,
			func(ds DelayStats) bool { return ds.Phase.Limited && ds.TargetBitrate <= 10_000 },
			"limited-phase capped update")
		c.Check(len(limitedUpdates) > 0, "limited recipe produced at least one tagged update")
		for _, ds := range limitedUpdates {
			c.Check(ds.Phase.Limited && ds.Phase.Epoch == 1, "limited update tagged epoch 1, got %+v", ds.Phase)
			c.Check(ds.TargetBitrate <= 10_000, "limited candidate never raises above the 10000 start, got %d", ds.TargetBitrate)
		}
		c.Check(limBWE.GetTargetBitrate() <= 10_000,
			"applied target does not grow under the limited phase, got %d", limBWE.GetTargetBitrate())

		// --- Release end-to-end: a new unlimited phase resumes growth --------
		// Start limited so the first phase's candidates are held, then release
		// and feed enough consecutive unlimited rounds for the phase-boundary
		// reset to establish the new baseline and emit epoch-2 updates.
		relClk := newTaskClock(taskRecipeBase)
		relMem := &taskMemWriter{}
		relBWE := taskNewBWE(t, relClk, relMem)
		relWriter := relBWE.AddStream(taskTCCStreamInfo(), relMem)
		relHook := newTaskUpdateHook(relBWE)
		c.Check(relBWE.SetApplicationLimited(true) == nil, "release scenario starts limited")
		taskRunRecipeRounds(t, c, relBWE, relWriter, relClk, 0, 4)
		heldLimited := relHook.collectUntil(c, 5*time.Second,
			func(ds DelayStats) bool { return ds.Phase.Limited }, "initial limited update")
		c.Check(len(heldLimited) > 0 && relBWE.GetTargetBitrate() <= 10_000,
			"limited opening holds the target at %d", relBWE.GetTargetBitrate())

		c.Check(relBWE.SetApplicationLimited(false) == nil, "release limitation for growth phase")
		c.Check(taskAppEpoch(relBWE) == 2, "release creates epoch 2")
		taskRunRecipeRounds(t, c, relBWE, relWriter, relClk, 4, 7)
		grown := relHook.collectUntil(c, 8*time.Second,
			func(ds DelayStats) bool { return !ds.Phase.Limited && ds.Phase.Epoch == 2 && ds.TargetBitrate > 10_000 },
			"epoch-2 growth update")
		var growthUpdate *DelayStats
		for i := range grown {
			ds := grown[i]
			if !ds.Phase.Limited && ds.Phase.Epoch == 2 && ds.TargetBitrate > 10_000 {
				growthUpdate = &ds
			}
		}
		c.Check(growthUpdate != nil, "post-release unlimited phase produced a growing epoch-2 update")
		if growthUpdate != nil {
			c.Check(!growthUpdate.Phase.Limited && growthUpdate.Phase.Epoch == 2, "growth update carries epoch 2, got %+v", growthUpdate.Phase)
			c.Check(growthUpdate.TargetBitrate > 10_000, "new-phase candidate grew past the held start, got %d", growthUpdate.TargetBitrate)
		}
		c.Check(relBWE.GetTargetBitrate() > 10_000,
			"applied target grows after release, got %d", relBWE.GetTargetBitrate())
	})
}

// TestApplicationLifecycle covers the public state machine, the closed-state
// error contract, concurrent access and Close waiting for in-flight control
// work.
func TestApplicationLifecycle(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		clk := newTaskClock(taskRecipeBase)
		mem := &taskMemWriter{}
		bwe := taskNewBWE(t, clk, mem)

		c.Check(!bwe.ApplicationLimited(), "fresh estimator defaults to unrestricted")
		c.Check(taskAppEpoch(bwe) == 0, "fresh epoch is 0")

		c.Check(bwe.SetApplicationLimited(true) == nil, "set limited")
		c.Check(bwe.ApplicationLimited(), "state reads limited")
		c.Check(taskAppEpoch(bwe) == 1, "epoch advances on real change")
		c.Check(bwe.SetApplicationLimited(true) == nil, "repeat set is accepted")
		c.Check(taskAppEpoch(bwe) == 1, "repeat set does not advance epoch")

		c.Check(bwe.SetApplicationLimited(false) == nil, "clear limited")
		c.Check(!bwe.ApplicationLimited(), "state reads unrestricted")
		c.Check(taskAppEpoch(bwe) == 2, "clear advances epoch")
		c.Check(bwe.SetApplicationLimited(false) == nil, "repeat clear is accepted")
		c.Check(taskAppEpoch(bwe) == 2, "repeat clear does not advance epoch")

		// Concurrent toggles, queries and sends must be race-free and never
		// corrupt the phase state.
		rtpWriter := bwe.AddStream(taskTCCStreamInfo(), mem)
		var wg sync.WaitGroup
		for g := 0; g < 4; g++ {
			wg.Add(1)
			go func(id int) {
				defer wg.Done()
				for i := 0; i < 100; i++ {
					_ = bwe.SetApplicationLimited(i%2 == 0)
					_ = bwe.ApplicationLimited()
					if i%10 == 0 {
						seq := uint16(1000 + id*100 + i/10) //nolint:gosec // small test sequences
						taskSendTCC(c, rtpWriter, seq, 64)
					}
				}
			}(g)
		}
		wg.Wait()
		c.Check(len(mem.recorded()) > 0, "concurrent sends reached the memory writer")

		// Closed-state contract on a dedicated estimator.
		lifeMem := &taskMemWriter{}
		lifeBWE := taskNewBWE(t, newTaskClock(taskRecipeBase), lifeMem)
		c.Check(lifeBWE.SetApplicationLimited(true) == nil, "pre-close limited state")
		require.NoError(t, lifeBWE.Close())
		c.Check(lifeBWE.isClosed(), "estimator reports closed")
		err := lifeBWE.SetApplicationLimited(true)
		c.Check(errors.Is(err, ErrSendSideBWEClosed), "SetApplicationLimited after Close returns ErrSendSideBWEClosed, got %v", err)
		c.Check(lifeBWE.ApplicationLimited(), "last phase value remains observable after close")
		err = lifeBWE.WriteRTCP([]rtcp.Packet{&rtcp.TransportLayerCC{}}, nil)
		c.Check(errors.Is(err, ErrSendSideBWEClosed), "WriteRTCP after Close returns ErrSendSideBWEClosed, got %v", err)
		c.Check(lifeBWE.Close() == nil, "Close is idempotent")

		// Close must wait for control work that is still in flight. A gate
		// holding the delay callback models a backlogged pipeline update.
		closeClk := newTaskClock(taskRecipeBase)
		closeMem := &taskMemWriter{}
		closeBWE := taskNewBWE(t, closeClk, closeMem)
		closeWriter := closeBWE.AddStream(taskTCCStreamInfo(), closeMem)
		hook := newTaskUpdateHook(closeBWE)
		for round := 0; round < 4; round++ {
			taskSendRecipeRound(c, closeWriter, closeClk, round)
			taskFeedRecipeRound(t, c, closeBWE, closeClk, round)
		}
		_ = hook.waitUpdate(c, 3*time.Second, "lifecycle prime update")

		entered, release, done := hook.armGate()
		taskSendRecipeRound(c, closeWriter, closeClk, 4)
		taskFeedRecipeRound(t, c, closeBWE, closeClk, 4)
		select {
		case <-entered:
		case <-time.After(3 * time.Second):
			c.Check(false, "lifecycle gate never entered")
			return
		}

		closeDone := make(chan error, 1)
		go func() { closeDone <- closeBWE.Close() }()
		// The gate still holds the delay pipeline inside its callback, so
		// delayController.Close's WaitGroup cannot finish and the close
		// channel must not be signaled yet. This implication is deterministic;
		// the release and closeDone barriers below provide the synchronization.
		c.Check(!closeBWE.isClosed(), "Close must not release the close record while control work is blocked")

		close(release)
		select {
		case <-done:
		case <-time.After(3 * time.Second):
			c.Check(false, "lifecycle gated update did not finish")
			return
		}
		select {
		case err := <-closeDone:
			c.Check(err == nil, "Close after control work drains returns nil, got %v", err)
		case <-time.After(3 * time.Second):
			c.Check(false, "Close did not finish after the pipeline drained")
		}
		c.Check(closeBWE.isClosed(), "estimator is closed after drained Close")
		hook.disarm()
	})
}
