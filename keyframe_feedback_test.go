// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package rtcp

import (
	"bytes"
	"testing"
	"time"

	"github.com/pion/rtcp/task_review/taskcheck"
)

// syntheticClock is a deterministic monotonic clock; no real camera or network
// is involved, every packet stays in memory.
type syntheticClock struct {
	now time.Time
}

func newSyntheticClock() *syntheticClock {
	return &syntheticClock{now: time.Unix(1_000, 0)}
}

func (c *syntheticClock) advance(d time.Duration) time.Time {
	c.now = c.now.Add(d)

	return c.now
}

func marshalCheck(c *taskcheck.C, p Packet, label string) []byte {
	raw, err := p.Marshal()
	c.Check(err == nil, "%s marshal failed: %v", label, err)

	return raw
}

func decodePLI(c *taskcheck.C, raw []byte, label string) *PictureLossIndication {
	pkts, err := Unmarshal(raw)
	c.Check(err == nil, "%s unmarshal failed: %v", label, err)
	c.Check(len(pkts) == 1, "%s unmarshal produced %d packets, want 1", label, len(pkts))
	if len(pkts) != 1 {
		return nil
	}
	pli, ok := pkts[0].(*PictureLossIndication)
	c.Check(ok, "%s decoded %T, want *PictureLossIndication", label, pkts[0])

	return pli
}

func decodeFIR(c *taskcheck.C, raw []byte, label string) *FullIntraRequest {
	pkts, err := Unmarshal(raw)
	c.Check(err == nil, "%s unmarshal failed: %v", label, err)
	c.Check(len(pkts) == 1, "%s unmarshal produced %d packets, want 1", label, len(pkts))
	if len(pkts) != 1 {
		return nil
	}
	fir, ok := pkts[0].(*FullIntraRequest)
	c.Check(ok, "%s decoded %T, want *FullIntraRequest", label, pkts[0])

	return fir
}

// TestTaskKeyframeFeedbackLifecycle drives two sources, a pair of duplicate PLI
// requests and FIR requests through real Marshal/Unmarshal, and walks through
// duplicate plan queries, failed-send retry, FIR sequence 255 -> 0, a late
// keyframe, a generation change and a timeout, comparing every byte handed to
// the upper layer.
func TestTaskKeyframeFeedbackLifecycle(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		clock := newSyntheticClock()
		t0 := clock.now
		const (
			cooldown = 100 * time.Millisecond
			maxWait  = time.Second
			senderA  = uint32(9001)
			mediaA   = uint32(1111)
			senderB  = uint32(9002)
			mediaB   = uint32(2222)
		)
		merger := NewKeyframeMerger()
		err := merger.ConfigureSource("cam-a", KeyframeSourceConfig{
			Kind: KeyframePLI, MediaSSRC: mediaA, SenderSSRC: senderA,
			MinRetransmitInterval: cooldown, MaxWait: maxWait,
		})
		c.Check(err == nil, "configure cam-a: %v", err)
		err = merger.ConfigureSource("cam-b", KeyframeSourceConfig{
			Kind: KeyframeFIR, MediaSSRC: mediaB, SenderSSRC: senderB,
			// The first FIR on the wire carries exactly this initial value;
			// the next cycle wraps it from 255 to 0.
			InitialFIRSequenceNumber: 255,
			MinRetransmitInterval:    cooldown, MaxWait: maxWait,
		})
		c.Check(err == nil, "configure cam-b: %v", err)
		seq, known := merger.FIRSequenceNumber(senderB, mediaB)
		c.Check(known && seq == 255, "seeded FIR seq=%d known=%v, want 255 before any cycle", seq, known)

		// delivered records exactly the bytes that were successfully handed to
		// the (in-memory) upper-layer sender.
		var delivered [][]byte
		expectedPLI := marshalCheck(c, &PictureLossIndication{SenderSSRC: senderA, MediaSSRC: mediaA}, "expected PLI")

		// --- duplicate PLI requests merge into one plan ---------------------
		err = merger.Request("cam-a", "sub-1", 1, t0)
		c.Check(err == nil, "first PLI request: %v", err)
		err = merger.Request("cam-a", "sub-2", 1, t0)
		c.Check(err == nil, "duplicate PLI request: %v", err)

		statusA, err := merger.Status("cam-a", t0)
		c.Check(err == nil, "status cam-a: %v", err)
		c.Check(statusA.State == KeyframeStatePending, "cam-a state=%s, want pending", statusA.State)
		c.Check(statusA.MergedRequests == 2, "merged requesters=%d, want 2", statusA.MergedRequests)
		c.Check(statusA.PendingPlans == 1, "pending plans=%d, want 1", statusA.PendingPlans)
		c.Check(statusA.Generation == 1, "generation=%d, want 1", statusA.Generation)

		statusB, err := merger.Status("cam-b", t0)
		c.Check(err == nil, "status cam-b: %v", err)
		c.Check(statusB.State == KeyframeStateIdle, "cam-b state=%s, want idle (source isolation)", statusB.State)
		c.Check(statusB.PendingPlans == 0, "idle source pending plans=%d, want 0", statusB.PendingPlans)

		// Repeated plan queries return the same plan and consume nothing.
		plan1, ok, err := merger.Plan("cam-a", t0)
		c.Check(err == nil, "first plan query: %v", err)
		c.Check(ok, "first plan query returned no plan")
		plan1Again, ok, err := merger.Plan("cam-a", clock.advance(10*time.Millisecond))
		c.Check(err == nil, "second plan query: %v", err)
		c.Check(ok, "second plan query returned no plan")
		c.Check(plan1.Token == plan1Again.Token, "plan token changed across queries: %d vs %d", plan1.Token, plan1Again.Token)
		c.Check(plan1.Attempts == 1 && plan1Again.Attempts == 1, "query must not consume the request")
		c.Check(plan1.Kind == KeyframePLI, "plan kind=%s, want PLI", plan1.Kind)
		c.Check(plan1.Sendable(clock.now), "first PLI plan must be sendable immediately")
		c.Check(plan1.MediaSSRC == mediaA && plan1.SenderSSRC == senderA, "plan SSRCs wrong")

		pliWire := marshalCheck(c, plan1.Packet, "PLI plan")
		pli := decodePLI(c, pliWire, "PLI plan")
		if pli != nil {
			c.Check(pli.SenderSSRC == senderA, "PLI sender SSRC=%d, want %d", pli.SenderSSRC, senderA)
			c.Check(pli.MediaSSRC == mediaA, "PLI media SSRC=%d, want %d", pli.MediaSSRC, mediaA)
		}
		c.Check(bytes.Equal(pliWire, expectedPLI), "PLI plan bytes differ from expected packet")

		// --- failed send keeps the plan, then a successful retry ------------
		err = merger.SubmitSend("cam-a", plan1.Token, SendFailed, clock.advance(10*time.Millisecond))
		c.Check(err == nil, "failed send submission: %v", err)
		planAfterFail, ok, err := merger.Plan("cam-a", clock.now)
		c.Check(err == nil, "plan after failed send: %v", err)
		c.Check(ok && planAfterFail.Token == plan1.Token, "failed send must not consume the plan")
		c.Check(len(delivered) == 0, "failed send must not deliver bytes")

		err = merger.SubmitSend("cam-a", plan1.Token, SendSubmitted, clock.advance(10*time.Millisecond))
		c.Check(err == nil, "successful send submission: %v", err)
		delivered = append(delivered, pliWire)
		statusA, err = merger.Status("cam-a", clock.now)
		c.Check(err == nil, "status after send: %v", err)
		c.Check(statusA.State == KeyframeStateWaiting, "state after send=%s, want waiting", statusA.State)
		_, ok, err = merger.Plan("cam-a", clock.now)
		c.Check(err == nil, "plan query while waiting: %v", err)
		c.Check(!ok, "no plan may be queried while waiting for the keyframe")

		// Before the cooldown elapses no retransmission is minted.
		timedOut, err := merger.Tick(clock.advance(20 * time.Millisecond))
		c.Check(err == nil, "tick inside cooldown: %v", err)
		c.Check(len(timedOut) == 0, "unexpected timeout: %v", timedOut)
		_, ok, _ = merger.Plan("cam-a", clock.now)
		c.Check(!ok, "retransmission appeared before the cooldown elapsed")

		// After the cooldown a retransmission plan appears; PLI has no sequence
		// number and follows the same cooldown.
		timedOut, err = merger.Tick(clock.advance(80 * time.Millisecond)) // t0 + 130ms
		c.Check(err == nil, "tick at cooldown boundary: %v", err)
		c.Check(len(timedOut) == 0, "unexpected timeout at cooldown boundary: %v", timedOut)
		plan2, ok, err := merger.Plan("cam-a", clock.now)
		c.Check(err == nil, "retransmit plan query: %v", err)
		c.Check(ok, "retransmit plan missing after cooldown")
		c.Check(plan2.Token != plan1.Token, "retransmission must carry a new token")
		c.Check(plan2.Attempts == 2, "retransmission attempts=%d, want 2", plan2.Attempts)
		pliRetransmit := marshalCheck(c, plan2.Packet, "PLI retransmission")
		c.Check(bytes.Equal(pliRetransmit, expectedPLI), "PLI retransmission bytes differ")
		err = merger.SubmitSend("cam-a", plan2.Token, SendSubmitted, clock.advance(10*time.Millisecond))
		c.Check(err == nil, "retransmission submission: %v", err)
		delivered = append(delivered, pliRetransmit)

		// --- late keyframe: an older generation must not close the cycle -----
		err = merger.NotifyKeyframe("cam-a", 0, clock.advance(10*time.Millisecond))
		c.Check(err == nil, "late keyframe notification: %v", err)
		statusA, _ = merger.Status("cam-a", clock.now)
		c.Check(statusA.State == KeyframeStateWaiting && statusA.Generation == 1,
			"late generation-0 keyframe changed state=%s gen=%d", statusA.State, statusA.Generation)
		err = merger.NotifyKeyframe("cam-a", 1, clock.now)
		c.Check(err == nil, "matching keyframe notification: %v", err)
		statusA, _ = merger.Status("cam-a", clock.now)
		c.Check(statusA.State == KeyframeStateIdle, "matching keyframe state=%s, want idle", statusA.State)

		// --- FIR source: sequence 255 on the wire, kept within the cycle -----
		err = merger.Request("cam-b", "sub-3", 7, clock.advance(10*time.Millisecond))
		c.Check(err == nil, "FIR request: %v", err)
		firPlan1, ok, err := merger.Plan("cam-b", clock.now)
		c.Check(err == nil && ok, "FIR plan: ok=%v err=%v", ok, err)
		c.Check(firPlan1.Kind == KeyframeFIR, "plan kind=%s, want FIR", firPlan1.Kind)
		fir255Wire := marshalCheck(c, firPlan1.Packet, "FIR plan seq 255")
		fir := decodeFIR(c, fir255Wire, "FIR plan seq 255")
		if fir != nil {
			c.Check(fir.SenderSSRC == senderB, "FIR sender SSRC=%d, want %d", fir.SenderSSRC, senderB)
			c.Check(fir.MediaSSRC == 0, "FIR packet media SSRC=%d, want 0, media SSRC belongs in the entry", fir.MediaSSRC)
			c.Check(len(fir.FIR) == 1, "FIR entries=%d, want 1", len(fir.FIR))
			if len(fir.FIR) == 1 {
				c.Check(fir.FIR[0].SSRC == mediaB, "FIR entry SSRC=%d, want %d", fir.FIR[0].SSRC, mediaB)
				c.Check(fir.FIR[0].SequenceNumber == 255, "FIR seq=%d, want 255", fir.FIR[0].SequenceNumber)
			}
		}
		c.Check(fir255Wire[16] == 255, "FIR wire seq byte at offset 16=%d, want 255", fir255Wire[16])
		// The stored counter already points at the next cycle, which wraps to 0.
		nextSeq, known := merger.FIRSequenceNumber(senderB, mediaB)
		c.Check(known && nextSeq == 0, "next-cycle FIR seq=%d known=%v, want 0", nextSeq, known)

		err = merger.SubmitSend("cam-b", firPlan1.Token, SendSubmitted, clock.advance(10*time.Millisecond))
		c.Check(err == nil, "FIR first send: %v", err)
		delivered = append(delivered, fir255Wire)

		// In-cycle retransmission keeps the same command sequence number.
		timedOut, err = merger.Tick(clock.advance(cooldown))
		c.Check(err == nil, "FIR cooldown tick: %v", err)
		c.Check(len(timedOut) == 0, "FIR cycle timed out unexpectedly: %v", timedOut)
		firPlan2, ok, err := merger.Plan("cam-b", clock.now)
		c.Check(err == nil && ok, "FIR retransmit plan: ok=%v err=%v", ok, err)
		firRetransmit := marshalCheck(c, firPlan2.Packet, "FIR retransmission")
		c.Check(bytes.Equal(firRetransmit, fir255Wire), "FIR retransmission must reuse seq 255 and identical bytes")
		err = merger.SubmitSend("cam-b", firPlan2.Token, SendSubmitted, clock.now)
		c.Check(err == nil, "FIR retransmission send: %v", err)
		delivered = append(delivered, firRetransmit)
		err = merger.NotifyKeyframe("cam-b", 7, clock.advance(10*time.Millisecond))
		c.Check(err == nil, "FIR gen-7 keyframe: %v", err)

		// New cycle on the same SSRC pair advances 255 -> 0; the generation-only
		// change does not reset the counter to the configured initial value.
		err = merger.Request("cam-b", "sub-3", 8, clock.advance(40*time.Millisecond))
		c.Check(err == nil, "FIR next-generation request: %v", err)
		firPlan3, ok, err := merger.Plan("cam-b", clock.now)
		c.Check(err == nil && ok, "FIR gen-8 plan: ok=%v err=%v", ok, err)
		fir0Wire := marshalCheck(c, firPlan3.Packet, "FIR plan seq 0")
		fir0 := decodeFIR(c, fir0Wire, "FIR plan seq 0")
		if fir0 != nil && len(fir0.FIR) == 1 {
			c.Check(fir0.FIR[0].SequenceNumber == 0, "FIR seq=%d, want 0 after wrap", fir0.FIR[0].SequenceNumber)
			c.Check(fir0.FIR[0].SSRC == mediaB, "wrapped FIR entry lost media SSRC")
		}
		c.Check(fir0Wire[16] == 0, "FIR wire seq byte=%d, want 0", fir0Wire[16])
		nextSeq, _ = merger.FIRSequenceNumber(senderB, mediaB)
		c.Check(nextSeq == 1, "next-cycle FIR seq=%d, want 1 after the 255 -> 0 cycle", nextSeq)
		c.Check(!bytes.Equal(fir0Wire, fir255Wire), "FIR seq 0 and 255 wires must differ")
		expectedFIR0 := marshalCheck(c, &FullIntraRequest{
			SenderSSRC: senderB,
			FIR:        []FIREntry{{SSRC: mediaB, SequenceNumber: 0}},
		}, "expected FIR seq 0")
		c.Check(bytes.Equal(fir0Wire, expectedFIR0), "FIR seq 0 bytes differ from expected packet")
		err = merger.SubmitSend("cam-b", firPlan3.Token, SendSubmitted, clock.advance(10*time.Millisecond))
		c.Check(err == nil, "FIR seq-0 send: %v", err)
		delivered = append(delivered, fir0Wire)
		err = merger.NotifyKeyframe("cam-b", 8, clock.advance(10*time.Millisecond))
		c.Check(err == nil, "FIR gen-8 keyframe: %v", err)

		// --- generation change invalidates the old plan token ---------------
		err = merger.Request("cam-a", "sub-1", 2, clock.advance(10*time.Millisecond))
		c.Check(err == nil, "gen-2 request: %v", err)
		gen2Plan, ok, err := merger.Plan("cam-a", clock.now)
		c.Check(err == nil && ok, "gen-2 plan: ok=%v err=%v", ok, err)
		c.Check(gen2Plan.Generation == 2, "gen-2 plan generation=%d", gen2Plan.Generation)
		err = merger.SubmitSend("cam-a", plan2.Token, SendSubmitted, clock.now)
		c.Check(err == ErrKeyframeUnknownPlan, "stale token submit err=%v, want ErrKeyframeUnknownPlan", err)
		err = merger.NotifyKeyframe("cam-a", 1, clock.now)
		c.Check(err == nil, "stale gen-1 keyframe: %v", err)
		statusA, _ = merger.Status("cam-a", clock.now)
		c.Check(statusA.State == KeyframeStatePending && statusA.Generation == 2,
			"stale keyframe disturbed gen-2 cycle: state=%s gen=%d", statusA.State, statusA.Generation)
		err = merger.NotifyKeyframe("cam-a", 2, clock.now)
		c.Check(err == nil, "gen-2 keyframe: %v", err)

		// --- timeout, then a later request opens a fresh cycle ---------------
		t3 := clock.advance(10 * time.Millisecond)
		err = merger.Request("cam-a", "sub-1", 3, t3)
		c.Check(err == nil, "gen-3 request: %v", err)
		timedOut, err = merger.Tick(clock.advance(500 * time.Millisecond)) // halfway to MaxWait
		c.Check(err == nil, "tick before deadline: %v", err)
		c.Check(len(timedOut) == 0, "timed out before MaxWait: %v", timedOut)
		statusA, _ = merger.Status("cam-a", clock.now)
		c.Check(statusA.State == KeyframeStatePending, "state before deadline=%s, want pending", statusA.State)
		timedOut, err = merger.Tick(clock.advance(500 * time.Millisecond)) // reaches t3 + MaxWait
		c.Check(err == nil, "tick at deadline: %v", err)
		c.Check(len(timedOut) == 1 && timedOut[0] == "cam-a", "timeout report=%v, want [cam-a]", timedOut)
		statusA, _ = merger.Status("cam-a", clock.now)
		c.Check(statusA.State == KeyframeStateTimedOut, "state=%s, want timed-out", statusA.State)
		c.Check(statusA.PendingPlans == 0, "timed-out source still exposes a plan")
		_, ok, _ = merger.Plan("cam-a", clock.now)
		c.Check(!ok, "timed-out source returned a plan")
		err = merger.Request("cam-a", "sub-1", 4, clock.advance(100*time.Millisecond))
		c.Check(err == nil, "request after timeout: %v", err)
		statusA, _ = merger.Status("cam-a", clock.now)
		c.Check(statusA.State == KeyframeStatePending && statusA.Generation == 4,
			"post-timeout cycle state=%s gen=%d", statusA.State, statusA.Generation)

		// --- compare every byte delivered to the upper layer ----------------
		c.Check(len(delivered) == 5, "delivered packets=%d, want 5", len(delivered))
		want := [][]byte{expectedPLI, expectedPLI, fir255Wire, fir255Wire, expectedFIR0}
		if len(delivered) == len(want) {
			for i := range want {
				c.Check(bytes.Equal(delivered[i], want[i]), "delivered[%d] bytes differ from expected", i)
				// Every delivered byte must survive the real RTCP parser.
				pkts, perr := Unmarshal(delivered[i])
				c.Check(perr == nil && len(pkts) == 1, "delivered[%d] round trip failed: %v", i, perr)
			}
		}
	})
}

// TestTaskKeyframeFeedbackRevocation covers subscriber disconnects: revoked
// requesters never block other subscribers, and cancelling all requesters
// removes an unsent plan while an already-sent cycle keeps waiting.
func TestTaskKeyframeFeedbackRevocation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		clock := newSyntheticClock()
		const cooldown = 50 * time.Millisecond
		merger := NewKeyframeMerger()
		err := merger.ConfigureSource("cam-a", KeyframeSourceConfig{
			Kind: KeyframePLI, MediaSSRC: 10, SenderSSRC: 20,
			MinRetransmitInterval: cooldown, MaxWait: time.Second,
		})
		c.Check(err == nil, "configure: %v", err)
		err = merger.ConfigureSource("cam-b", KeyframeSourceConfig{
			Kind: KeyframeFIR, MediaSSRC: 30, SenderSSRC: 40,
			MinRetransmitInterval: cooldown, MaxWait: time.Second,
		})
		c.Check(err == nil, "configure cam-b: %v", err)

		err = merger.Request("cam-a", "r1", 1, clock.now)
		c.Check(err == nil, "r1 request: %v", err)
		err = merger.Request("cam-a", "r2", 1, clock.now)
		c.Check(err == nil, "r2 request: %v", err)
		err = merger.Request("cam-b", "r3", 1, clock.now)
		c.Check(err == nil, "cam-b request: %v", err)

		err = merger.Revoke("cam-a", "r1", clock.now)
		c.Check(err == nil, "revoke r1: %v", err)
		statusA, _ := merger.Status("cam-a", clock.now)
		c.Check(statusA.MergedRequests == 1, "merged after one revoke=%d, want 1", statusA.MergedRequests)
		c.Check(statusA.PendingPlans == 1, "remaining subscriber lost the shared plan")
		statusB, _ := merger.Status("cam-b", clock.now)
		c.Check(statusB.MergedRequests == 1, "revoke on cam-a touched cam-b")

		// Revoking an unknown requester is harmless.
		err = merger.Revoke("cam-a", "nobody", clock.now)
		c.Check(err == nil, "revoke unknown requester: %v", err)
		statusA, _ = merger.Status("cam-a", clock.now)
		c.Check(statusA.MergedRequests == 1 && statusA.PendingPlans == 1, "unknown revoke changed state")

		// Last requester leaving cancels the plan that was never sent.
		err = merger.Revoke("cam-a", "r2", clock.now)
		c.Check(err == nil, "revoke r2: %v", err)
		statusA, _ = merger.Status("cam-a", clock.now)
		c.Check(statusA.State == KeyframeStateIdle, "state after full revoke=%s, want idle", statusA.State)
		c.Check(statusA.PendingPlans == 0, "unsent plan survived full revoke")
		_, ok, _ := merger.Plan("cam-a", clock.now)
		c.Check(!ok, "plan returned after full revoke")
		statusB, _ = merger.Status("cam-b", clock.now)
		c.Check(statusB.State == KeyframeStatePending, "cam-b plan cancelled by cam-a revoke")
		// End the independent cam-b cycle so the final timeout tick is
		// attributable to cam-a alone.
		err = merger.Revoke("cam-b", "r3", clock.now)
		c.Check(err == nil, "revoke cam-b r3: %v", err)
		statusB, _ = merger.Status("cam-b", clock.now)
		c.Check(statusB.State == KeyframeStateIdle, "cam-b state after revoke=%s, want idle", statusB.State)

		// A fresh subscriber can start a new cycle and actually send it.
		err = merger.Request("cam-a", "r4", 2, clock.advance(time.Millisecond))
		c.Check(err == nil, "r4 request: %v", err)
		plan, ok, _ := merger.Plan("cam-a", clock.now)
		c.Check(ok && plan.Generation == 2, "new cycle after revoke missing")
		err = merger.SubmitSend("cam-a", plan.Token, SendSubmitted, clock.now)
		c.Check(err == nil, "send after revoke: %v", err)
		err = merger.Revoke("cam-a", "r4", clock.now)
		c.Check(err == nil, "revoke while waiting: %v", err)
		statusA, _ = merger.Status("cam-a", clock.now)
		c.Check(statusA.State == KeyframeStateWaiting, "sent cycle must keep waiting after revoke, got %s", statusA.State)

		// No retransmission is minted for a cycle with no requesters left.
		_, err = merger.Tick(clock.advance(cooldown + time.Millisecond))
		c.Check(err == nil, "post-revoke cooldown tick: %v", err)
		_, ok, _ = merger.Plan("cam-a", clock.now)
		c.Check(!ok, "retransmission minted after all requesters revoked")
		statusA, _ = merger.Status("cam-a", clock.now)
		c.Check(statusA.State == KeyframeStateWaiting, "orphaned cycle left waiting state early: %s", statusA.State)

		// The orphaned cycle still reaches its timeout like any other.
		timedOut, err := merger.Tick(clock.advance(time.Second))
		c.Check(err == nil, "timeout tick: %v", err)
		c.Check(len(timedOut) == 1 && timedOut[0] == "cam-a", "timeout report=%v", timedOut)
		statusA, _ = merger.Status("cam-a", clock.now)
		c.Check(statusA.State == KeyframeStateTimedOut, "orphaned cycle state=%s, want timed-out", statusA.State)
	})
}

// TestTaskKeyframeFeedbackClockAndTokens covers the monotonic-clock guarantee,
// opaque plan tokens, cooldown-held plans and configuration errors.
func TestTaskKeyframeFeedbackClockAndTokens(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		clock := newSyntheticClock()
		merger := NewKeyframeMerger()
		err := merger.ConfigureSource("cam-a", KeyframeSourceConfig{
			Kind: KeyframePLI, MediaSSRC: 1, SenderSSRC: 2,
			MinRetransmitInterval: 100 * time.Millisecond, MaxWait: time.Second,
		})
		c.Check(err == nil, "configure: %v", err)

		// Backwards time is rejected on every timed entry point.
		err = merger.Request("cam-a", "r1", 1, clock.now)
		c.Check(err == nil, "request: %v", err)
		past := clock.now.Add(-time.Millisecond)
		c.Check(merger.Request("cam-a", "r1", 1, past) == ErrKeyframeClockWentBackwards, "request accepted backwards time")
		_, _, err = merger.Plan("cam-a", past)
		c.Check(err == ErrKeyframeClockWentBackwards, "plan accepted backwards time: %v", err)
		_, err = merger.Status("cam-a", past)
		c.Check(err == ErrKeyframeClockWentBackwards, "status accepted backwards time: %v", err)
		_, err = merger.Tick(past)
		c.Check(err == ErrKeyframeClockWentBackwards, "tick accepted backwards time: %v", err)
		c.Check(merger.NotifyKeyframe("cam-a", 1, past) == ErrKeyframeClockWentBackwards, "keyframe accepted backwards time")
		c.Check(merger.Revoke("cam-a", "r1", past) == ErrKeyframeClockWentBackwards, "revoke accepted backwards time")

		// Unknown source and malformed configuration.
		_, _, err = merger.Plan("missing", clock.now)
		c.Check(err == ErrKeyframeUnknownSource, "unknown source err=%v", err)
		c.Check(merger.Request("missing", "r1", 1, clock.now) == ErrKeyframeUnknownSource, "request on unknown source accepted")
		c.Check(merger.ConfigureSource("", KeyframeSourceConfig{}) != nil, "empty source id accepted")
		c.Check(merger.ConfigureSource("bad", KeyframeSourceConfig{
			MinRetransmitInterval: -1, MaxWait: time.Second,
		}) != nil, "negative cooldown accepted")
		c.Check(merger.Request("cam-a", "", 1, clock.now) != nil, "empty requester id accepted")

		// An unknown token can never drive a send.
		plan, ok, _ := merger.Plan("cam-a", clock.now)
		c.Check(ok, "plan missing")
		c.Check(merger.SubmitSend("cam-a", plan.Token+999, SendSubmitted, clock.now) == ErrKeyframeUnknownPlan,
			"unknown token accepted")

		// After a successful send, the next generation's plan is held in the
		// merged state until the cooldown releases it.
		err = merger.SubmitSend("cam-a", plan.Token, SendSubmitted, clock.now)
		c.Check(err == nil, "send: %v", err)
		err = merger.Request("cam-a", "r2", 2, clock.now)
		c.Check(err == nil, "gen-2 request inside cooldown: %v", err)
		status, _ := merger.Status("cam-a", clock.now)
		c.Check(status.State == KeyframeStateMerged, "cooldown-held state=%s, want merged", status.State)
		c.Check(status.PendingPlans == 1, "merged cycle exposes no plan")
		held, ok, _ := merger.Plan("cam-a", clock.now)
		c.Check(ok, "held plan not queryable")
		c.Check(!held.Sendable(clock.now), "held plan reports sendable early")
		c.Check(held.Generation == 2, "held plan generation=%d, want 2", held.Generation)
		c.Check(merger.SubmitSend("cam-a", held.Token, SendSubmitted, clock.now) != nil,
			"send accepted while cooldown holds the plan")
		_, err = merger.Tick(clock.advance(100 * time.Millisecond))
		c.Check(err == nil, "cooldown release tick: %v", err)
		status, _ = merger.Status("cam-a", clock.now)
		c.Check(status.State == KeyframeStatePending, "released state=%s, want pending", status.State)
		released, ok, _ := merger.Plan("cam-a", clock.now)
		c.Check(ok && released.Token == held.Token, "release replaced the held plan token")
		c.Check(released.Sendable(clock.now), "released plan still not sendable")
		err = merger.SubmitSend("cam-a", released.Token, SendSubmitted, clock.now)
		c.Check(err == nil, "send after release: %v", err)

		// Reconfiguring a source discards its cycles and old tokens.
		err = merger.ConfigureSource("cam-a", KeyframeSourceConfig{
			Kind: KeyframeFIR, MediaSSRC: 1, SenderSSRC: 2,
			MinRetransmitInterval: time.Millisecond, MaxWait: time.Second,
		})
		c.Check(err == nil, "reconfigure: %v", err)
		status, _ = merger.Status("cam-a", clock.now)
		c.Check(status.State == KeyframeStateIdle, "reconfigured source kept cycle state: %s", status.State)
		c.Check(merger.SubmitSend("cam-a", released.Token, SendSubmitted, clock.now) == ErrKeyframeUnknownPlan,
			"old token survived reconfiguration")
	})
}
