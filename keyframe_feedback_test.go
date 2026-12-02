// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package rtcp

import (
	"bytes"
	"encoding/binary"
	"slices"
	"testing"
	"time"

	"github.com/pion/rtcp/task_review/taskcheck"
)

// keyframeSink stands in for the upper-layer RTCP transport: the merger only
// produces bytes in memory, and every block handed to the sender is recorded
// here so the regression can compare the exact wire bytes.
type keyframeSink struct {
	sent [][]byte
}

func (s *keyframeSink) deliver(p *KeyframePlan) {
	s.sent = append(s.sent, p.Bytes())
}

func goldenPLIBytes(senderSSRC, mediaSSRC uint32) []byte {
	raw, err := Marshal([]Packet{&PictureLossIndication{
		SenderSSRC: senderSSRC,
		MediaSSRC:  mediaSSRC,
	}})
	if err != nil {
		panic(err)
	}
	return raw
}

func goldenFIRBytes(senderSSRC, mediaSSRC uint32, sequence uint8) []byte {
	raw, err := Marshal([]Packet{&FullIntraRequest{
		SenderSSRC: senderSSRC,
		MediaSSRC:  mediaSSRC,
		FIR:        []FIREntry{{SSRC: mediaSSRC, SequenceNumber: sequence}},
	}})
	if err != nil {
		panic(err)
	}
	return raw
}

// TestTaskKeyframeFeedbackEndToEnd drives two configured sources through the
// full lifecycle described by the task: a duplicated PLI pair is merged into
// one plan, a failed send is retried with the same bytes, PLI resends obey
// the cooldown, a FIR source wraps its 8-bit sequence from 255 to 0 across
// cycles, a late generation-matching keyframe closes the PLI cycle, a
// subscription generation change invalidates the old token, and finally the
// FIR cycle times out. Every emitted block goes through the real Pion RTCP
// Marshal/Unmarshal codec and the bytes handed to the upper layer are
// compared against independently marshaled golden packets.
func TestTaskKeyframeFeedbackEndToEnd(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const (
			pliFeedbackSSRC = uint32(0x87654321) // local feedback sender for source A
			pliMediaSSRC    = uint32(0x12345678) // previewed video source A
			pliGeneration   = uint64(7)

			firFeedbackSSRC = uint32(0xFEEDFACE) // local feedback sender for source B
			firMediaSSRC    = uint32(0xDEADBEEF) // video source B that only accepts FIR
			firGeneration   = uint64(1)
		)

		base := time.Unix(1700000000, 0)
		now := base
		advance := func(d time.Duration) time.Time {
			now = now.Add(d)
			return now
		}

		merger := NewKeyframeMerger()
		sink := &keyframeSink{}

		srcPLI, err := merger.AddSource(KeyframeSourceConfig{
			Name:              "preview-cam-pli",
			Kind:              KeyframePLI,
			MediaSSRC:         pliMediaSSRC,
			FeedbackSSRC:      pliFeedbackSSRC,
			Generation:        pliGeneration,
			MinResendInterval: 100 * time.Millisecond,
			MaxWait:           time.Second,
		})
		c.Check(err == nil, "add PLI source: %v", err)
		srcFIR, err := merger.AddSource(KeyframeSourceConfig{
			Name:               "edge-cam-fir",
			Kind:               KeyframeFIR,
			MediaSSRC:          firMediaSSRC,
			FeedbackSSRC:       firFeedbackSSRC,
			Generation:         firGeneration,
			MinResendInterval:  40 * time.Millisecond,
			MaxWait:            400 * time.Millisecond,
			FIRInitialSequence: 255,
		})
		c.Check(err == nil, "add FIR source: %v", err)
		if err != nil {
			return
		}
		c.Check(slices.Equal(merger.SourceNames(), []string{"edge-cam-fir", "preview-cam-pli"}),
			"sources are registered under isolated names: %v", merger.SourceNames())

		// ------------------------------------------------------------------
		// 1) A pair of duplicate PLI requests from two subscribers on the
		//    same source + subscription generation merges into one plan.
		// ------------------------------------------------------------------
		planFirst, err := srcPLI.Request("subscriber-alice", now)
		c.Check(err == nil && planFirst != nil, "first PLI request accepted: %v", err)
		planDuplicate, err := srcPLI.Request("subscriber-bob", now)
		c.Check(err == nil && planDuplicate != nil, "duplicate PLI request accepted: %v", err)
		if planFirst == nil || planDuplicate == nil {
			return
		}
		c.Check(planFirst.Token() == planDuplicate.Token(),
			"duplicate PLI requests share one plan token (%s)", planFirst.Token())
		c.Check(planDuplicate.MergedRequests() == 2,
			"merged request count is 2, got %d", planDuplicate.MergedRequests())
		c.Check(len(planDuplicate.Requesters()) == 2,
			"two distinct requesters recorded, got %v", planDuplicate.Requesters())

		statusPLI, err := srcPLI.Status(now)
		c.Check(err == nil, "PLI status after merge: %v", err)
		c.Check(statusPLI.State == KeyframeStateMerged,
			"phase after merge is merged, got %s", statusPLI.State)
		c.Check(statusPLI.HasPlan && statusPLI.PlanToken == planFirst.Token(),
			"status exposes the current plan token")
		c.Check(statusPLI.SendDue, "freshly merged plan is due for sending")
		c.Check(statusPLI.MergedRequests == 2, "status reports merged count 2")

		// ------------------------------------------------------------------
		// 2) The same Plan can be queried repeatedly: identical token and
		//    bytes, and queries neither advance the cooldown nor consume
		//    requests.
		// ------------------------------------------------------------------
		query1, err := srcPLI.Plan(now)
		c.Check(err == nil && query1 != nil, "Plan query 1: %v", err)
		query2, err := srcPLI.Plan(now)
		c.Check(err == nil && query2 != nil, "Plan query 2: %v", err)
		if query1 == nil || query2 == nil {
			return
		}
		c.Check(query1.Token() == query2.Token() && query1.Token() == planFirst.Token(),
			"repeated Plan queries return the same opaque token")
		c.Check(bytes.Equal(query1.Bytes(), query2.Bytes()),
			"repeated Plan queries return byte-identical RTCP")
		c.Check(query1.State() == KeyframeStateMerged,
			"Plan query does not change phase (still merged), got %s", query1.State())

		statusAfterQuery, err := srcPLI.Status(now)
		c.Check(err == nil, "PLI status after queries: %v", err)
		c.Check(statusAfterQuery.SendCommits == 0 && statusAfterQuery.LastSendAt.IsZero(),
			"queries do not start the send cooldown")
		c.Check(statusAfterQuery.MergedRequests == 2,
			"queries do not consume merged requests")

		// Real Marshal/Unmarshal round-trip of the merged PLI.
		pliGolden := goldenPLIBytes(pliFeedbackSSRC, pliMediaSSRC)
		c.Check(bytes.Equal(query1.Bytes(), pliGolden),
			"handed PLI bytes equal an independently marshaled PLI")
		decoded, err := Unmarshal(query1.Bytes())
		c.Check(err == nil && len(decoded) == 1, "PLI goes through real Unmarshal: pkts=%d err=%v", len(decoded), err)
		pli, ok := decoded[0].(*PictureLossIndication)
		c.Check(ok, "decoded PLI has concrete type *PictureLossIndication, got %T", decoded[0])
		if ok {
			c.Check(pli.SenderSSRC == pliFeedbackSSRC, "PLI sender SSRC is the local feedback SSRC: %08x", pli.SenderSSRC)
			c.Check(pli.MediaSSRC == pliMediaSSRC, "PLI media SSRC sits in MediaSSRC field: %08x", pli.MediaSSRC)
		}
		c.Check(query1.Bytes()[0] == 0x81, "PLI header byte V=2 FMT=FormatPLI(1): %02x", query1.Bytes()[0])
		c.Check(query1.Bytes()[1] == uint8(TypePayloadSpecificFeedback), "PLI PT=206: %02x", query1.Bytes()[1])
		c.Check(binary.BigEndian.Uint16(query1.Bytes()[2:4]) == 2, "PLI RTCP length word is 2")
		c.Check(query1.Kind() == KeyframePLI && query1.Packet() != nil, "plan exposes its PLI packet")

		// ------------------------------------------------------------------
		// 3) Send failure retry: the bytes are handed to the upper layer,
		//    the submit fails, the plan stays pending and the retry carries
		//    the same token and bytes; only a successful commit starts the
		//    cooldown.
		// ------------------------------------------------------------------
		sink.deliver(query1) // upper layer send attempt #1 (fails below)
		advance(time.Millisecond)
		c.Check(srcPLI.ReportSendFailure(query1.Token(), now) == nil,
			"upper layer reports failed submit")

		statusPLI, err = srcPLI.Status(now)
		c.Check(err == nil, "PLI status after failure: %v", err)
		c.Check(statusPLI.State == KeyframeStatePendingSend,
			"failed submit leaves plan pending-send, got %s", statusPLI.State)
		c.Check(statusPLI.SendFailures == 1 && statusPLI.SendCommits == 0,
			"failure counted once and no successful commit yet")

		// A notification for a token the merger never issued is rejected.
		c.Check(srcPLI.CommitSend(KeyframePlanToken{id: 999999}, now) != nil,
			"success notification with unknown token is rejected")

		retryPlan, err := srcPLI.Plan(now)
		c.Check(err == nil && retryPlan != nil, "Plan for retry: %v", err)
		if retryPlan == nil {
			return
		}
		c.Check(retryPlan.Token() == query1.Token(), "retry reuses the same plan token")
		c.Check(bytes.Equal(retryPlan.Bytes(), sink.sent[0]),
			"retry bytes are identical to the first block handed up")
		sink.deliver(retryPlan) // upper layer send attempt #2 (succeeds)

		advance(10 * time.Millisecond)
		c.Check(srcPLI.CommitSend(retryPlan.Token(), now) == nil,
			"upper layer reports successful submit")
		statusPLI, err = srcPLI.Status(now)
		c.Check(err == nil, "PLI status after commit: %v", err)
		c.Check(statusPLI.State == KeyframeStateWaitingKeyframe,
			"successful commit moves cycle to waiting-keyframe, got %s", statusPLI.State)
		c.Check(statusPLI.SendCommits == 1, "exactly one successful commit")
		c.Check(statusPLI.LastSendAt.Equal(now), "cooldown anchored at the successful commit time")
		c.Check(statusPLI.NextResendAt.Equal(now.Add(100*time.Millisecond)),
			"next PLI resend is last-send + MinResendInterval")

		// PLI resends obey the same cooldown: not due inside the interval,
		// due (same token, identical bytes) once it elapses. PLI has no FIR
		// sequence number.
		immediate, err := srcPLI.Plan(now)
		c.Check(err == nil && immediate != nil, "immediate Plan after commit: %v", err)
		if immediate != nil {
			c.Check(!immediate.SendDue() && immediate.State() == KeyframeStateWaitingKeyframe,
				"PLI resend suppressed inside cooldown (state=%s due=%v)", immediate.State(), immediate.SendDue())
		}

		advance(99 * time.Millisecond) // commit at T+11ms; cooldown ends at T+111ms
		nearDue, err := srcPLI.Plan(now)
		c.Check(err == nil && nearDue != nil, "Plan 99ms into cooldown: %v", err)
		if nearDue != nil {
			c.Check(!nearDue.SendDue(), "PLI resend still not due 1ms before cooldown elapses")
		}

		advance(time.Millisecond) // now == commit + 100ms
		dueResend, err := srcPLI.Plan(now)
		c.Check(err == nil && dueResend != nil, "Plan at cooldown boundary: %v", err)
		if dueResend != nil {
			c.Check(dueResend.SendDue() && dueResend.State() == KeyframeStatePendingSend,
				"cooldown elapsed -> PLI resend pending (state=%s due=%v)", dueResend.State(), dueResend.SendDue())
			c.Check(dueResend.Token() == query1.Token(), "PLI resend keeps the cycle token")
			c.Check(bytes.Equal(dueResend.Bytes(), pliGolden),
				"PLI resend bytes stay identical (PLI has no sequence number)")
		}
		sink.deliver(dueResend) // upper layer resend #3
		advance(5 * time.Millisecond)
		c.Check(srcPLI.CommitSend(dueResend.Token(), now) == nil, "PLI cooldown resend committed")
		statusPLI, _ = srcPLI.Status(now)
		c.Check(statusPLI.SendCommits == 2 && statusPLI.State == KeyframeStateWaitingKeyframe,
			"PLI resend commit counted and cycle back to waiting")

		// Caller clocks must be monotonic: going backwards is rejected and
		// does not move the source's time base.
		_, errBackwardPlan := srcPLI.Plan(base.Add(time.Millisecond))
		c.Check(errBackwardPlan != nil, "Plan with backwards timestamp is rejected")
		_, errBackwardRequest := srcPLI.Request("time-traveler", base.Add(time.Millisecond))
		c.Check(errBackwardRequest != nil, "Request with backwards timestamp is rejected")
		statusPLI, err = srcPLI.Status(now)
		c.Check(err == nil && statusPLI.HasPlan, "source still functional after rejected backwards time")

		// ------------------------------------------------------------------
		// 4) Source B is FIR with initial sequence 255. The first cycle
		//    carries 255 on the wire; ending the cycle and opening a new one
		//    advances the 8-bit sequence to 0 (wrap). Both blocks pass the
		//    real codec and match golden FIR packets.
		// ------------------------------------------------------------------
		advance(10 * time.Millisecond)
		firPlan1, err := srcFIR.Request("subscriber-fir-1", now)
		c.Check(err == nil && firPlan1 != nil, "first FIR request: %v", err)
		if firPlan1 == nil {
			return
		}
		c.Check(firPlan1.Kind() == KeyframeFIR, "source B plan kind is FIR")
		c.Check(firPlan1.FIRSequence() == 255,
			"first FIR cycle uses caller-provided initial sequence 255, got %d", firPlan1.FIRSequence())

		fir255Golden := goldenFIRBytes(firFeedbackSSRC, firMediaSSRC, 255)
		c.Check(bytes.Equal(firPlan1.Bytes(), fir255Golden), "FIR seq=255 bytes match independently marshaled golden")
		sink.deliver(firPlan1) // upper layer FIR block #4

		firWire1, err := Unmarshal(firPlan1.Bytes())
		c.Check(err == nil && len(firWire1) == 1, "FIR seq=255 real Unmarshal: pkts=%d err=%v", len(firWire1), err)
		firPacket1, ok := firWire1[0].(*FullIntraRequest)
		c.Check(ok, "decoded FIR has concrete type *FullIntraRequest, got %T", firWire1[0])
		if ok {
			c.Check(firPacket1.SenderSSRC == firFeedbackSSRC, "FIR sender SSRC is the feedback SSRC")
			c.Check(firPacket1.MediaSSRC == firMediaSSRC, "FIR common media SSRC matches configured source")
			c.Check(len(firPacket1.FIR) == 1, "FIR carries exactly one entry, got %d", len(firPacket1.FIR))
			c.Check(firPacket1.FIR[0].SSRC == firMediaSSRC,
				"FIR media SSRC is placed inside the request entry: %08x", firPacket1.FIR[0].SSRC)
			c.Check(firPacket1.FIR[0].SequenceNumber == 255, "FIR entry sequence decodes to 255")
		}
		c.Check(firPlan1.Bytes()[0] == 0x84, "FIR header byte V=2 FMT=FormatFIR(4): %02x", firPlan1.Bytes()[0])
		c.Check(firPlan1.Bytes()[1] == uint8(TypePayloadSpecificFeedback), "FIR PT=206: %02x", firPlan1.Bytes()[1])
		c.Check(firPlan1.Bytes()[16] == 255, "wire FIR sequence octet at offset 16 is 255, got %d", firPlan1.Bytes()[16])

		// A keyframe for B's current generation ends cycle 1.
		advance(2 * time.Millisecond)
		c.Check(srcFIR.ConfirmKeyframe(firGeneration, now) == nil, "generation-matching FIR keyframe ends cycle 1")
		c.Check(srcFIR.ConfirmKeyframe(firGeneration, now) != nil, "second keyframe confirmation with no cycle is rejected")

		// New cycle -> sequence advances once: 255 wraps to 0.
		advance(5 * time.Millisecond)
		firPlan2, err := srcFIR.Request("subscriber-fir-1", now)
		c.Check(err == nil && firPlan2 != nil, "second FIR cycle request: %v", err)
		if firPlan2 == nil {
			return
		}
		c.Check(firPlan2.Token() != firPlan1.Token(), "new FIR cycle issues a new opaque token")
		c.Check(firPlan2.FIRSequence() == 0,
			"new FIR cycle advances sequence 255 -> 0 modulo 256, got %d", firPlan2.FIRSequence())

		fir0Golden := goldenFIRBytes(firFeedbackSSRC, firMediaSSRC, 0)
		c.Check(bytes.Equal(firPlan2.Bytes(), fir0Golden), "FIR seq=0 bytes match independently marshaled golden")
		sink.deliver(firPlan2) // upper layer FIR block #5

		firWire2, err := Unmarshal(firPlan2.Bytes())
		c.Check(err == nil && len(firWire2) == 1, "FIR seq=0 real Unmarshal: pkts=%d err=%v", len(firWire2), err)
		firPacket2, ok := firWire2[0].(*FullIntraRequest)
		c.Check(ok, "decoded second FIR has concrete type *FullIntraRequest, got %T", firWire2[0])
		if ok && len(firPacket2.FIR) == 1 {
			c.Check(firPacket2.FIR[0].SequenceNumber == 0, "FIR entry sequence decodes to 0 after wrap")
			c.Check(firPacket2.FIR[0].SSRC == firMediaSSRC, "wrapped FIR entry still targets the media SSRC")
		}
		c.Check(firPlan2.Bytes()[16] == 0, "wire FIR sequence octet at offset 16 is 0 after wrap, got %d", firPlan2.Bytes()[16])

		// Commit the seq=0 cycle so it is in the waiting phase when the
		// timeout step is reached.
		advance(time.Millisecond)
		c.Check(srcFIR.CommitSend(firPlan2.Token(), now) == nil, "FIR seq=0 send committed")

		// ------------------------------------------------------------------
		// 5) Late keyframe for source A: the actual keyframe arrives after
		//    the retries/resends but inside MaxWait and for A's generation;
		//    it ends the current cycle. Stale confirmations/results cannot
		//    revive anything.
		// ------------------------------------------------------------------
		advance(250 * time.Millisecond) // A cycle started at T0; MaxWait is 1s
		c.Check(srcPLI.ConfirmKeyframe(pliGeneration, now) == nil,
			"late keyframe matching A's current generation ends the cycle")
		statusPLI, err = srcPLI.Status(now)
		c.Check(err == nil, "PLI status after keyframe: %v", err)
		c.Check(!statusPLI.HasPlan && statusPLI.State == KeyframeStateIdle,
			"PLI returns to idle after the keyframe, got %s", statusPLI.State)
		afterKeyframe, err := srcPLI.Plan(now)
		c.Check(err == nil && afterKeyframe == nil, "no plan is queryable after cycle completion")
		c.Check(srcPLI.ConfirmKeyframe(pliGeneration, now) != nil,
			"keyframe confirmation after cycle completion is rejected")
		c.Check(srcPLI.CommitSend(query1.Token(), now) != nil,
			"old A plan token success notification cannot acknowledge a finished cycle")

		// ------------------------------------------------------------------
		// 6) Generation change (换代) on A: the old plan token is dead; a
		//    new request opens a fresh generation-tagged cycle, and neither
		//    the old token's success nor an old-generation keyframe
		//    confirmation can confirm the new requests.
		// ------------------------------------------------------------------
		advance(10 * time.Millisecond)
		newPLIGeneration := pliGeneration + 1
		c.Check(srcPLI.UpdateGeneration(newPLIGeneration, now) == nil, "PLI subscription generation advances")

		planGen2, err := srcPLI.Request("subscriber-alice", now)
		c.Check(err == nil && planGen2 != nil, "request on the new generation: %v", err)
		if planGen2 != nil {
			c.Check(planGen2.Generation() == newPLIGeneration, "new plan is tagged with generation %d", newPLIGeneration)
			c.Check(planGen2.Token() != query1.Token(), "generation change issues a fresh opaque token")
			// The wire encoding does not carry the local generation; the PLI
			// bytes are therefore still the same SSRC packet.
			c.Check(bytes.Equal(planGen2.Bytes(), pliGolden),
				"generation is merger-local and does not change PLI wire bytes")
		}

		c.Check(srcPLI.CommitSend(query1.Token(), now) != nil,
			"old generation plan's success notification is rejected after 换代")
		statusPLI, err = srcPLI.Status(now)
		c.Check(err == nil, "PLI status on new generation: %v", err)
		c.Check(statusPLI.State == KeyframeStateMerged && statusPLI.SendCommits == 0,
			"new-generation cycle starts merged with no commits, got state=%s commits=%d",
			statusPLI.State, statusPLI.SendCommits)

		c.Check(srcPLI.ConfirmKeyframe(pliGeneration, now) != nil,
			"keyframe confirmation for the old generation is rejected")
		statusPLI, _ = srcPLI.Status(now)
		c.Check(statusPLI.HasPlan, "new-generation cycle stays open after a stale generation confirmation")
		c.Check(srcPLI.ConfirmKeyframe(newPLIGeneration, now) == nil,
			"current-generation keyframe closes the new cycle")

		// ------------------------------------------------------------------
		// 7) Timeout on source B: its seq=0 cycle deadline (cycle start
		//    T_FIR2 + 400ms) has passed; the interface must show timed-out,
		//    the dead token cannot be confirmed, and a later request opens a
		//    new cycle whose FIR sequence continues 0 -> 1.
		// ------------------------------------------------------------------
		advance(150 * time.Millisecond) // past B2 deadline (T_FIR2 = T0+133ms, deadline T0+533ms)
		statusFIR, err := srcFIR.Status(now)
		c.Check(err == nil, "FIR status at timeout: %v", err)
		c.Check(statusFIR.State == KeyframeStateTimedOut,
			"FIR cycle reports timed-out, got %s", statusFIR.State)
		c.Check(!statusFIR.SendDue, "timed-out plan is no longer send-due")
		c.Check(statusFIR.FIRSequence == 0, "timed-out cycle retains its seq 0")

		timedOutPlan, err := srcFIR.Plan(now)
		c.Check(err == nil && timedOutPlan != nil, "Plan still returns the expired snapshot: %v", err)
		if timedOutPlan != nil {
			c.Check(timedOutPlan.State() == KeyframeStateTimedOut, "Plan snapshot shows timed-out")
		}
		c.Check(srcFIR.ConfirmKeyframe(firGeneration, now) != nil,
			"keyframe confirmation after timeout cannot close the dead cycle")

		advance(time.Millisecond)
		firPlan3, err := srcFIR.Request("subscriber-fir-1", now)
		c.Check(err == nil && firPlan3 != nil, "request after timeout opens a new cycle: %v", err)
		if firPlan3 != nil {
			c.Check(firPlan3.Token() != firPlan2.Token(), "post-timeout cycle gets a new token")
			c.Check(firPlan3.FIRSequence() == 1,
				"FIR sequence keeps advancing per SSRC pair after timeout (0 -> 1), got %d", firPlan3.FIRSequence())
		}

		// ------------------------------------------------------------------
		// Compare every byte block actually handed to the upper layer, in
		// delivery order, against the expected RTCP packets.
		// ------------------------------------------------------------------
		expectedBlocks := [][]byte{
			pliGolden,    // PLI first attempt (failed submit)
			pliGolden,    // PLI retry after failure
			pliGolden,    // PLI cooldown resend
			fir255Golden, // FIR cycle 1, sequence 255
			fir0Golden,   // FIR cycle 2, sequence 0
		}
		c.Check(len(sink.sent) == len(expectedBlocks),
			"upper layer received %d byte blocks, expected %d", len(sink.sent), len(expectedBlocks))
		for i, want := range expectedBlocks {
			if i < len(sink.sent) {
				c.Check(bytes.Equal(sink.sent[i], want),
					"handed-up byte block #%d (order %d) matches the expected marshaled RTCP", i+1, i+1)
			}
		}
	})
}

// TestTaskKeyframeRevokeCancelAndGeneration covers subscriber lifecycle and
// cross-generation FIR sequence continuity that the main end-to-end scenario
// does not focus on: one disconnected subscriber never blocks the others,
// withdrawing every requester before send cancels the unsent plan, a token of
// a cancelled plan is stale, source state stays isolated, and the FIR
// sequence is maintained per (feedback SSRC, media SSRC) pair and is not reset
// when only the subscription generation changes.
func TestTaskKeyframeRevokeCancelAndGeneration(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		base := time.Unix(1700001000, 0)
		merger := NewKeyframeMerger()

		// --- Two subscribers on one PLI source; one disconnects. ----------
		pliSrc, err := merger.AddSource(KeyframeSourceConfig{
			Name:              "revoke-pli",
			Kind:              KeyframePLI,
			MediaSSRC:         0x00000001,
			FeedbackSSRC:      0x00000002,
			Generation:        1,
			MinResendInterval: time.Minute, // keep the waiting phase visible in this short timeline
			MaxWait:           time.Second,
		})
		c.Check(err == nil, "add revoke-pli source: %v", err)

		_, err = pliSrc.Request("sub-1", base)
		c.Check(err == nil, "sub-1 request: %v", err)
		merged, err := pliSrc.Request("sub-2", base)
		c.Check(err == nil && merged != nil, "sub-2 request: %v", err)
		status, err := pliSrc.Status(base)
		c.Check(err == nil, "status with two requesters: %v", err)
		c.Check(len(status.Requesters) == 2 && status.MergedRequests == 2,
			"two requesters merged, got %v (hits=%d)", status.Requesters, status.MergedRequests)

		c.Check(pliSrc.Revoke("sub-1", base.Add(time.Millisecond)) == nil, "disconnect sub-1 revoked")
		status, err = pliSrc.Status(base.Add(time.Millisecond))
		c.Check(err == nil, "status after one revoke: %v", err)
		c.Check(len(status.Requesters) == 1 && status.HasPlan,
			"the remaining subscriber keeps the plan alive: requesters=%v", status.Requesters)

		c.Check(pliSrc.Revoke("ghost", base.Add(2*time.Millisecond)) != nil,
			"revoking an unknown requester is rejected")

		plan, err := pliSrc.Plan(base.Add(2 * time.Millisecond))
		c.Check(err == nil && plan != nil, "plan still queryable after peer disconnect: %v", err)
		if plan != nil {
			c.Check(plan.Requesters()[0] == "sub-2", "only sub-2 remains, got %v", plan.Requesters())
			c.Check(pliSrc.CommitSend(plan.Token(), base.Add(3*time.Millisecond)) == nil,
				"remaining subscriber's plan send committed")
		}
		status, _ = pliSrc.Status(base.Add(3 * time.Millisecond))
		c.Check(status.State == KeyframeStateWaitingKeyframe,
			"cycle waits for keyframe after the surviving subscriber's send, got %s", status.State)

		// Revoking the last requester after a successful send does not cancel
		// the already-on-the-wire cycle.
		c.Check(pliSrc.Revoke("sub-2", base.Add(4*time.Millisecond)) == nil,
			"last subscriber disconnects after send")
		status, _ = pliSrc.Status(base.Add(4 * time.Millisecond))
		c.Check(status.HasPlan && status.State == KeyframeStateWaitingKeyframe,
			"committed cycle survives all requesters leaving, state=%s", status.State)
		c.Check(pliSrc.ConfirmKeyframe(1, base.Add(5*time.Millisecond)) == nil,
			"keyframe confirmation closes the cycle")

		// --- All requesters withdraw before any send: cancel the plan. ----
		cancelSrc, err := merger.AddSource(KeyframeSourceConfig{
			Name:         "cancel-pli",
			Kind:         KeyframePLI,
			MediaSSRC:    0x00000003,
			FeedbackSSRC: 0x00000004,
			Generation:   1,
			MaxWait:      time.Second,
		})
		c.Check(err == nil, "add cancel-pli source: %v", err)

		cancelledPlan, err := cancelSrc.Request("sole-sub", base)
		c.Check(err == nil && cancelledPlan != nil, "sole request: %v", err)
		if cancelledPlan == nil {
			return
		}
		c.Check(cancelSrc.Revoke("sole-sub", base.Add(time.Millisecond)) == nil,
			"sole requester revokes before send")
		planAfterCancel, err := cancelSrc.Plan(base.Add(time.Millisecond))
		c.Check(err == nil && planAfterCancel == nil,
			"unsent plan is cancelled when all requesters withdraw")
		c.Check(cancelSrc.CommitSend(cancelledPlan.Token(), base.Add(2*time.Millisecond)) != nil,
			"cancelled plan token cannot commit a send")

		newCycle, err := cancelSrc.Request("new-sub", base.Add(3*time.Millisecond))
		c.Check(err == nil && newCycle != nil, "new request after cancellation: %v", err)
		if newCycle != nil {
			c.Check(newCycle.Token() != cancelledPlan.Token(),
				"post-cancellation request opens a fresh cycle/token")
		}

		// --- FIR sequence is per SSRC pair and survives 换代. -------------
		firSrc, err := merger.AddSource(KeyframeSourceConfig{
			Name:               "generation-fir",
			Kind:               KeyframeFIR,
			MediaSSRC:          0x000000AA,
			FeedbackSSRC:       0x000000BB,
			Generation:         1,
			MaxWait:            time.Second,
			FIRInitialSequence: 7,
		})
		c.Check(err == nil, "add generation-fir source: %v", err)

		firCycle1, err := firSrc.Request("fir-sub", base)
		c.Check(err == nil && firCycle1 != nil, "FIR request gen 1: %v", err)
		if firCycle1 != nil {
			c.Check(firCycle1.FIRSequence() == 7,
				"first FIR cycle uses configured initial sequence 7, got %d", firCycle1.FIRSequence())
		}

		// Only the subscription generation changes; the SSRC pair is fixed.
		c.Check(firSrc.UpdateGeneration(2, base.Add(time.Millisecond)) == nil,
			"subscription generation advances 1 -> 2")
		c.Check(firSrc.CommitSend(firCycle1.Token(), base.Add(2*time.Millisecond)) != nil,
			"old-generation FIR plan token is stale after 换代")

		firCycle2, err := firSrc.Request("fir-sub", base.Add(2*time.Millisecond))
		c.Check(err == nil && firCycle2 != nil, "FIR request on generation 2: %v", err)
		if firCycle2 != nil {
			c.Check(firCycle2.Generation() == 2, "new FIR cycle tagged generation 2")
			c.Check(firCycle2.FIRSequence() == 8,
				"FIR sequence continues on the SSRC pair across generation change (7 -> 8, not reset to 7), got %d",
				firCycle2.FIRSequence())

			wire, err := Unmarshal(firCycle2.Bytes())
			c.Check(err == nil && len(wire) == 1, "generation-2 FIR real Unmarshal: %v", err)
			if err == nil {
				firPacket, ok := wire[0].(*FullIntraRequest)
				c.Check(ok && len(firPacket.FIR) == 1, "decoded generation-2 FIR with one entry")
				if ok && len(firPacket.FIR) == 1 {
					c.Check(firPacket.FIR[0].SequenceNumber == 8, "wire FIR seq is 8 after generation-only change")
					c.Check(firPacket.FIR[0].SSRC == 0xAA, "wire FIR entry SSRC is the pair's media SSRC")
					c.Check(firPacket.SenderSSRC == 0xBB, "wire FIR sender SSRC is the pair's feedback SSRC")
				}
			}
		}

		// --- Merger-level isolation and configuration validation. --------
		c.Check(slices.Equal(merger.SourceNames(), []string{"cancel-pli", "generation-fir", "revoke-pli"}),
			"all three sources coexist with isolated names: %v", merger.SourceNames())

		firStatus, err := firSrc.Status(base.Add(3 * time.Millisecond))
		c.Check(err == nil, "FIR status after generation change: %v", err)
		c.Check(firStatus.Generation == 2 && firStatus.FIRSequence == 8 && firStatus.HasPlan,
			"FIR source state is independent and reflects generation 2 / seq 8")

		_, err = merger.AddSource(KeyframeSourceConfig{Name: "bad-config", Kind: KeyframeFIR})
		c.Check(err != nil, "configuration without positive MaxWait is rejected")
		_, err = merger.Source("never-added")
		c.Check(err != nil, "lookup of unknown source returns an error")
	})
}
