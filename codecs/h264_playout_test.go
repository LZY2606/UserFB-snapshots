// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package codecs

import (
	"bytes"
	"testing"
	"time"

	"github.com/pion/rtp"
	"github.com/pion/rtp/task_support/taskcheck"
)

// Every payload and expected stream below is written by hand instead of being
// produced by H264Payloader, so the expectations stay independent of the code
// under test.

var (
	auTestAUD    = []byte{0x09, 0xf0}
	auTestSPS    = []byte{0x67, 0x42, 0xc0, 0x1e, 0xd9, 0x05, 0x28}
	auTestPPS    = []byte{0x68, 0xce, 0x3c, 0x80}
	auTestSEI    = []byte{0x06, 0x05, 0x10, 0x20}
	auTestIDR    = []byte{0x65, 0x88, 0x84, 0x21, 0xa0}
	auTestNonIDR = []byte{0x41, 0x9a, 0x22, 0x33}
	auTestSlice  = []byte{0x41, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09}
)

const (
	auTestSSRC = 0x11223344
	auTestPT   = 96
)

// annexBStream joins NAL units with a handwritten four byte start code.
func annexBStream(nalus ...[]byte) []byte {
	out := []byte{}
	for _, nalu := range nalus {
		out = append(out, 0x00, 0x00, 0x00, 0x01)
		out = append(out, nalu...)
	}

	return out
}

// avcStream joins NAL units with a handwritten four byte length prefix.
func avcStream(nalus ...[]byte) []byte {
	out := []byte{}
	for _, nalu := range nalus {
		size := len(nalu)
		out = append(out, byte(size>>24), byte(size>>16), byte(size>>8), byte(size))
		out = append(out, nalu...)
	}

	return out
}

// auTestRTP writes an RTP version 2 datagram by hand.
func auTestRTP(ssrc uint32, pt uint8, seq uint16, timestamp uint32, marker bool, payload []byte) []byte {
	raw := make([]byte, 12+len(payload))
	raw[0] = 0x80 // version 2, no padding, no extension, no CSRC
	raw[1] = pt
	if marker {
		raw[1] |= 0x80
	}
	raw[2] = byte(seq >> 8)
	raw[3] = byte(seq)
	raw[4] = byte(timestamp >> 24)
	raw[5] = byte(timestamp >> 16)
	raw[6] = byte(timestamp >> 8)
	raw[7] = byte(timestamp)
	raw[8] = byte(ssrc >> 24)
	raw[9] = byte(ssrc >> 16)
	raw[10] = byte(ssrc >> 8)
	raw[11] = byte(ssrc)
	copy(raw[12:], payload)

	return raw
}

// auTestPacket parses a handwritten datagram for the batch interface.
func auTestPacket(raw []byte) *rtp.Packet {
	packet := &rtp.Packet{}
	if err := packet.Unmarshal(raw); err != nil {
		panic(err)
	}

	return packet
}

// stapAPayload aggregates NAL units into a handwritten STAP-A payload.
func stapAPayload(nalus ...[]byte) []byte {
	out := []byte{0x78}
	for _, nalu := range nalus {
		size := len(nalu)
		out = append(out, byte(size>>8), byte(size))
		out = append(out, nalu...)
	}

	return out
}

// fuPayloads fragments a NAL unit into handwritten FU-A payloads.
func fuPayloads(nalu []byte, fragmentSize int) [][]byte {
	indicator := byte(fuaNALUType) | (nalu[0] & naluRefIdcBitmask)
	fragmentType := nalu[0] & naluTypeBitmask

	var out [][]byte

	body := nalu[1:]
	for len(body) > 0 {
		size := fragmentSize
		if size > len(body) {
			size = len(body)
		}

		fuHeader := fragmentType
		if len(out) == 0 {
			fuHeader |= fuStartBitmask
		}
		if size == len(body) {
			fuHeader |= fuEndBitmask
		}

		payload := make([]byte, fuaHeaderSize+size)
		payload[0] = indicator
		payload[1] = fuHeader
		copy(payload[fuaHeaderSize:], body[:size])
		out = append(out, payload)

		body = body[size:]
	}

	return out
}

// auSpec describes one sender-side datagram of an access unit.
type auSpec struct {
	seq     uint16
	ts      uint32
	marker  bool
	payload []byte
}

// auSpecs builds a contiguous access unit, marking only the final datagram.
func auSpecs(startSeq uint16, ts uint32, payloads ...[]byte) []auSpec {
	specs := make([]auSpec, len(payloads))
	for i, payload := range payloads {
		specs[i] = auSpec{
			seq:     startSeq + uint16(i), //nolint:gosec // small test values
			ts:      ts,
			marker:  i == len(payloads)-1,
			payload: payload,
		}
	}

	return specs
}

// auBatchPackets converts sender specifications into rtp.Packet values.
func auBatchPackets(specs []auSpec) []*rtp.Packet {
	packets := make([]*rtp.Packet, len(specs))
	for i, spec := range specs {
		packets[i] = auTestPacket(auTestRTP(auTestSSRC, auTestPT, spec.seq, spec.ts, spec.marker, spec.payload))
	}

	return packets
}

// cloneSpecs deep copies the payload bytes so a test may mutate one packet.
func cloneSpecs(specs []auSpec) []auSpec {
	out := make([]auSpec, len(specs))
	for i, spec := range specs {
		out[i] = spec
		out[i].payload = append([]byte{}, spec.payload...)
	}

	return out
}

func TestH264Assembly(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// A normal access unit with an AUD, an aggregated SPS/PPS, a SEI and an
		// IDR slice: every NAL unit must survive in order.
		firstAU := auSpecs(100, 90000,
			auTestAUD,
			stapAPayload(auTestSPS, auTestPPS),
			auTestSEI,
			auTestIDR,
		)
		expectedFirst := annexBStream(auTestAUD, auTestSPS, auTestPPS, auTestSEI, auTestIDR)

		out, err := (&H264Packet{}).UnmarshalAccessUnit(auBatchPackets(firstAU))
		c.Check(err == nil, "normal multi NAL access unit was rejected: %v", err)
		c.Check(bytes.Equal(out, expectedFirst), "normal multi NAL access unit decoded to %x", out)

		// The batch interface keeps no streaming state, so a repeated call must
		// produce the same bytes.
		again, err := (&H264Packet{}).UnmarshalAccessUnit(auBatchPackets(firstAU))
		c.Check(err == nil && bytes.Equal(again, expectedFirst), "batch interface is not repeatable: %v", err)

		// FU-A: a handwritten fragmentation must reassemble into one NAL unit.
		fuParts := fuPayloads(auTestSlice, 3)
		c.Check(len(fuParts) == 3, "test FU split produced %d fragments, want 3", len(fuParts))

		fuSpecs := []auSpec{{seq: 210, ts: 180000, payload: auTestAUD}}
		fuSpecs = append(fuSpecs, auSpecs(211, 180000, fuParts...)...)
		fuSpecs = append(fuSpecs, auSpec{seq: 214, ts: 180000, payload: auTestSEI})
		for i := range fuSpecs {
			fuSpecs[i].marker = i == len(fuSpecs)-1
		}

		out, err = (&H264Packet{}).UnmarshalAccessUnit(auBatchPackets(fuSpecs))
		c.Check(err == nil, "FU-A access unit was rejected: %v", err)
		c.Check(bytes.Equal(out, annexBStream(auTestAUD, auTestSlice, auTestSEI)),
			"FU-A access unit decoded to %x", out)

		// IsAVC switches the output to length prefixed NAL units.
		out, err = (&H264Packet{IsAVC: true}).UnmarshalAccessUnit(auBatchPackets(firstAU))
		c.Check(err == nil, "AVC access unit was rejected: %v", err)
		c.Check(bytes.Equal(out, avcStream(auTestAUD, auTestSPS, auTestPPS, auTestSEI, auTestIDR)),
			"AVC access unit decoded to %x", out)

		// The batch interface requires packets already in sequence order.
		reversed := auBatchPackets(firstAU)
		reversed[1], reversed[2] = reversed[2], reversed[1]
		_, err = (&H264Packet{}).UnmarshalAccessUnit(reversed)
		c.Check(err != nil, "out of order batch was accepted")

		// Duplicate sequence numbers are rejected.
		duplicated := auBatchPackets(firstAU)
		duplicated = append(duplicated[:2], append([]*rtp.Packet{duplicated[1]}, duplicated[2:]...)...)
		_, err = (&H264Packet{}).UnmarshalAccessUnit(duplicated)
		c.Check(err != nil, "duplicate sequence batch was accepted")

		_, err = (&H264Packet{}).UnmarshalAccessUnit(nil)
		c.Check(err != nil, "empty batch was accepted")

		// Structural rejection: the batch interface is the single place that
		// validates a complete, ordered access unit.
		depacketizer := &H264Packet{}

		// Missing AUD.
		_, err = depacketizer.UnmarshalAccessUnit(auBatchPackets(auSpecs(10, 9000, auTestSEI, auTestIDR)))
		c.Check(err != nil, "access unit without AUD was accepted")

		// Two AUDs.
		_, err = depacketizer.UnmarshalAccessUnit(auBatchPackets(auSpecs(10, 9000, auTestAUD, auTestAUD, auTestIDR)))
		c.Check(err != nil, "access unit with two AUDs was accepted")

		// AUD hidden inside a STAP-A.
		_, err = depacketizer.UnmarshalAccessUnit(
			auBatchPackets(auSpecs(10, 9000, auTestAUD, stapAPayload(auTestPPS, auTestAUD))))
		c.Check(err != nil, "AUD inside STAP-A was accepted")

		// Truncated STAP-A.
		brokenSTAPA := stapAPayload(auTestSPS, auTestPPS)
		brokenSTAPA = brokenSTAPA[:len(brokenSTAPA)-1]
		_, err = depacketizer.UnmarshalAccessUnit(
			auBatchPackets(auSpecs(10, 9000, auTestAUD, brokenSTAPA)))
		c.Check(err != nil, "truncated STAP-A was accepted")

		// STAP-A with an empty item.
		_, err = depacketizer.UnmarshalAccessUnit(
			auBatchPackets(auSpecs(10, 9000, auTestAUD, []byte{0x78, 0x00, 0x00})))
		c.Check(err != nil, "STAP-A with an empty item was accepted")

		// Marker must be present and only on the last packet.
		noMarker := auSpecs(10, 9000, auTestAUD, auTestIDR)
		noMarker[len(noMarker)-1].marker = false
		_, err = depacketizer.UnmarshalAccessUnit(auBatchPackets(noMarker))
		c.Check(err != nil, "access unit without marker was accepted")

		earlyMarker := auSpecs(10, 9000, auTestAUD, auTestIDR, auTestSEI)
		earlyMarker[0].marker = true
		_, err = depacketizer.UnmarshalAccessUnit(auBatchPackets(earlyMarker))
		c.Check(err != nil, "marker before the last packet was accepted")

		// Sequence gap.
		gapped := auSpecs(10, 9000, auTestAUD, auTestIDR, auTestSEI)
		gapped[2].seq = 13
		_, err = depacketizer.UnmarshalAccessUnit(auBatchPackets(gapped))
		c.Check(err != nil, "sequence gap was accepted")

		// Mixed stream identity.
		mixed := auBatchPackets(auSpecs(10, 9000, auTestAUD, auTestIDR))
		mixed[1].PayloadType = 97
		_, err = depacketizer.UnmarshalAccessUnit(mixed)
		c.Check(err != nil, "mixed payload type was accepted")

		mixed = auBatchPackets(auSpecs(10, 9000, auTestAUD, auTestIDR))
		mixed[1].SSRC = 7
		_, err = depacketizer.UnmarshalAccessUnit(mixed)
		c.Check(err != nil, "mixed SSRC was accepted")

		mixed = auBatchPackets(auSpecs(10, 9000, auTestAUD, auTestIDR))
		mixed[1].Timestamp = 9001
		_, err = depacketizer.UnmarshalAccessUnit(mixed)
		c.Check(err != nil, "mixed timestamp was accepted")

		// FU-A structure.
		parts := fuParts
		fuSpecs = []auSpec{{seq: 10, ts: 9000, payload: auTestAUD}}
		fuSpecs = append(fuSpecs, auSpecs(11, 9000, parts...)...)

		noStart := cloneSpecs(fuSpecs)
		noStart[1].payload[1] &^= fuStartBitmask
		_, err = depacketizer.UnmarshalAccessUnit(auBatchPackets(noStart))
		c.Check(err != nil, "FU-A without start was accepted")

		noEnd := cloneSpecs(fuSpecs)
		noEnd[len(noEnd)-1].payload[1] &^= fuEndBitmask
		_, err = depacketizer.UnmarshalAccessUnit(auBatchPackets(noEnd))
		c.Check(err != nil, "FU-A without end was accepted")

		// A non final fragment that also claims to be a start is rejected.
		doubleStart := cloneSpecs(fuSpecs)
		doubleStart[2].payload[1] |= fuStartBitmask
		_, err = depacketizer.UnmarshalAccessUnit(auBatchPackets(doubleStart))
		c.Check(err != nil, "FU-A with a second start fragment was accepted")

		interrupted := []auSpec{
			{seq: 20, ts: 9000, payload: auTestAUD},
			{seq: 21, ts: 9000, payload: parts[0]},
			{seq: 22, ts: 9000, payload: auTestSEI},
			{seq: 23, ts: 9000, marker: true, payload: auTestIDR},
		}
		_, err = depacketizer.UnmarshalAccessUnit(auBatchPackets(interrupted))
		c.Check(err != nil, "interrupted FU-A was accepted")

		// A fragmented AUD is not allowed.
		_, err = depacketizer.UnmarshalAccessUnit(auBatchPackets(auSpecs(30, 9000, fuPayloads(auTestAUD, 1)...)))
		c.Check(err != nil, "fragmented AUD was accepted")

		// A failed batch must not disturb in-progress streaming FU state.
		streaming := &H264Packet{}
		streamOut, err := streaming.Unmarshal(parts[0])
		c.Check(err == nil && len(streamOut) == 0,
			"streaming FU start produced output early: %x %v", streamOut, err)

		_, err = streaming.UnmarshalAccessUnit(auBatchPackets(auSpecs(50, 270000, auTestAUD, []byte{0x7c})))
		c.Check(err != nil, "malformed batch was accepted")

		streamOut, err = streaming.Unmarshal(parts[1])
		c.Check(err == nil && len(streamOut) == 0, "streaming FU middle failed: %v", err)
		streamOut, err = streaming.Unmarshal(parts[2])
		c.Check(err == nil, "streaming FU end failed: %v", err)
		c.Check(bytes.Equal(streamOut, annexBStream(auTestSlice)),
			"failed batch polluted the streaming FU buffer: %x", streamOut)
	})
}

// Playout helpers.

const (
	playoutBaseTS   = uint32(90000)
	playoutBaseTime = 100 * time.Millisecond
	playoutDelay    = 200 * time.Millisecond
	playoutBaseDue  = playoutBaseTime + playoutDelay
)

func playoutDue(ts uint32) time.Duration {
	delta := int64(int32(ts - playoutBaseTS)) //nolint:gosec // intentional wrap-around

	return playoutBaseDue + time.Duration(delta)*time.Second/90000
}

func newTestPlayout(t *testing.T, window int) *H264Playout {
	t.Helper()

	playout, err := NewH264Playout(auTestSSRC, auTestPT, playoutBaseTS, playoutBaseTime, playoutDelay, window)
	if err != nil {
		t.Fatalf("NewH264Playout: %v", err)
	}

	return playout
}

func pushSpecs(playout *H264Playout, now time.Duration, specs []auSpec) error {
	for _, spec := range specs {
		raw := auTestRTP(auTestSSRC, auTestPT, spec.seq, spec.ts, spec.marker, spec.payload)
		if err := playout.Push(raw, now); err != nil {
			return err
		}
	}

	return nil
}

func frameTimestamps(frames []H264Frame) []uint32 {
	out := make([]uint32, len(frames))
	for i, frame := range frames {
		out[i] = frame.Timestamp
	}

	return out
}

func TestH264Deadline(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Constructor validation.
		_, err := NewH264Playout(auTestSSRC, 128, playoutBaseTS, 0, 0, 4)
		c.Check(err != nil, "payload type above 127 was accepted")

		_, err = NewH264Playout(auTestSSRC, auTestPT, playoutBaseTS, -time.Second, 0, 4)
		c.Check(err != nil, "negative base time was accepted")

		_, err = NewH264Playout(auTestSSRC, auTestPT, playoutBaseTS, 0, -time.Second, 4)
		c.Check(err != nil, "negative delay was accepted")

		_, err = NewH264Playout(auTestSSRC, auTestPT, playoutBaseTS, 0, 0, 1)
		c.Check(err != nil, "window of 1 was accepted")

		_, err = NewH264Playout(auTestSSRC, auTestPT, playoutBaseTS, 0, 0, 513)
		c.Check(err != nil, "window of 513 was accepted")

		_, err = NewH264Playout(auTestSSRC, auTestPT, playoutBaseTS, 0, 0, minPlayoutWindow)
		c.Check(err == nil, "minimum window was rejected: %v", err)

		_, err = NewH264Playout(auTestSSRC, auTestPT, playoutBaseTS, 0, 0, maxPlayoutWindow)
		c.Check(err == nil, "maximum window was rejected: %v", err)

		// A fragment arriving just before the deadline completes the access unit.
		playout := newTestPlayout(t, 16)
		au := auSpecs(100, playoutBaseTS, auTestAUD, auTestSEI, auTestIDR)
		due := playoutDue(playoutBaseTS)

		c.Check(pushSpecs(playout, 0, au[:2]) == nil, "buffering the first fragments failed")
		c.Check(len(playout.Advance(due-time.Nanosecond)) == 0, "access unit played before its deadline")

		c.Check(pushSpecs(playout, due, au[2:]) == nil, "filling the access unit at its deadline failed")
		frames := playout.Advance(due)
		c.Check(len(frames) == 1, "access unit was not played at its deadline")
		if len(frames) == 1 {
			c.Check(frames[0].Timestamp == playoutBaseTS, "frame timestamp was %d", frames[0].Timestamp)
			c.Check(frames[0].Due == due, "frame due was %v, want %v", frames[0].Due, due)
			c.Check(bytes.Equal(frames[0].AnnexB, annexBStream(auTestAUD, auTestSEI, auTestIDR)),
				"frame bytes were %x", frames[0].AnnexB)
		}

		// Fragments of one access unit may arrive out of order. The end fragment
		// arriving before the start must not leave stale FU data behind: the
		// playout sorts the buffered packets before depacketizing.
		scrambled := newTestPlayout(t, 16)
		scrambledParts := fuPayloads(auTestIDR, 1)
		c.Check(len(scrambledParts) == len(auTestIDR)-1, "IDR FU split produced %d fragments", len(scrambledParts))
		scrambledAU := []auSpec{{seq: 250, ts: playoutBaseTS, payload: auTestAUD}}
		scrambledAU = append(scrambledAU, auSpecs(251, playoutBaseTS, scrambledParts...)...)
		for i := range scrambledAU {
			scrambledAU[i].marker = i == len(scrambledAU)-1
		}

		arrival := make([]auSpec, 0, len(scrambledAU))
		arrival = append(arrival, scrambledAU[0], scrambledAU[len(scrambledAU)-1])
		arrival = append(arrival, scrambledAU[1:len(scrambledAU)-1]...)
		c.Check(pushSpecs(scrambled, 0, arrival) == nil, "buffering out of order fragments failed")
		frames = scrambled.Advance(playoutDue(playoutBaseTS))
		c.Check(len(frames) == 1 && bytes.Equal(frames[0].AnnexB, annexBStream(auTestAUD, auTestIDR)),
			"out of order fragments decoded to %x", frames)

		// After the deadline the missing fragment is refused, even without an
		// intervening Advance.
		lateTS := playoutBaseTS + 9000
		lateDue := playoutDue(lateTS)
		lateAU := auSpecs(200, lateTS, auTestAUD, auTestIDR)
		c.Check(pushSpecs(playout, 0, lateAU[:1]) == nil, "buffering late access unit start failed")
		lateRaw := auTestRTP(auTestSSRC, auTestPT, lateAU[1].seq, lateAU[1].ts, true, lateAU[1].payload)
		c.Check(playout.Push(lateRaw, lateDue+time.Nanosecond) != nil,
			"packet after the deadline was accepted before Advance")
		c.Check(len(playout.Advance(lateDue+time.Second)) == 0, "incomplete expired access unit was played")

		// Cache pressure rejects new packets without dropping old ones, and
		// accepting resumes once the queue drains.
		limited := newTestPlayout(t, 4)
		cacheAU := auSpecs(300, playoutBaseTS, auTestAUD, auTestSEI, auTestIDR) // 3 packets
		nextTS := playoutBaseTS + 9000
		nextAU := auSpecs(310, nextTS, auTestAUD, auTestIDR) // 2 packets

		c.Check(pushSpecs(limited, 0, cacheAU) == nil, "buffering the first access unit failed")
		c.Check(pushSpecs(limited, 0, nextAU[:1]) == nil, "buffering the next access unit start failed")

		fullRaw := auTestRTP(auTestSSRC, auTestPT, nextAU[1].seq, nextAU[1].ts, true, nextAU[1].payload)
		c.Check(limited.Push(fullRaw, 0) != nil, "packet was accepted past the window")
		c.Check(limited.packetCount == 4, "rejected packet changed the buffered packet count")

		frames = limited.Advance(playoutDue(playoutBaseTS))
		c.Check(len(frames) == 1 && bytes.Equal(frames[0].AnnexB, annexBStream(auTestAUD, auTestSEI, auTestIDR)),
			"buffered access unit was damaged by the rejected packet")

		c.Check(limited.Push(fullRaw, 0) == nil, "accepting resumed after the queue drained")
		c.Check(len(limited.Advance(playoutDue(nextTS))) == 1, "resumed access unit was not played")

		// A single access unit is capped at 1 MiB. A new packet that would push
		// the access unit over the cap is rejected without evicting anything.
		capped := newTestPlayout(t, 32)
		bigTS := playoutBaseTS
		bigAUD := auTestRTP(auTestSSRC, auTestPT, 800, bigTS, false, auTestAUD)
		c.Check(capped.Push(bigAUD, 0) == nil, "buffering the large access unit AUD failed")

		// Four FU fragments of 262139 body bytes reconstruct a NAL unit of
		// 4*262139+1 = 1048557 bytes. Together with the AUD datagram the access
		// unit is 1048563 bytes, under the 1 MiB cap.
		const bigFragment = 262139
		payload := make([]byte, fuaHeaderSize+bigFragment)
		payload[0] = byte(fuaNALUType)
		for i := 0; i < 4; i++ {
			payload[1] = 5 // IDR NAL type, no start or end bits
			if i == 0 {
				payload[1] |= fuStartBitmask
			}
			if i == 3 {
				payload[1] |= fuEndBitmask
			}
			raw := auTestRTP(auTestSSRC, auTestPT, uint16(801+i), bigTS, i == 3, payload)
			c.Check(capped.Push(raw, 0) == nil, "buffering large fragment %d failed", i)
		}

		overflow := []byte{byte(fuaNALUType), 5}
		overflow = append(overflow, make([]byte, 16)...)
		c.Check(capped.Push(auTestRTP(auTestSSRC, auTestPT, 805, bigTS, false, overflow), 0) != nil,
			"packet pushing the access unit over 1 MiB was accepted")
		c.Check(capped.packetCount == 5, "the rejected large packet changed the buffered count")

		frames = capped.Advance(playoutDue(bigTS))
		c.Check(len(frames) == 1, "the large access unit was not played")
		if len(frames) == 1 {
			// AUD datagram (start code + 2 bytes) and the reconstructed NAL unit.
			c.Check(len(frames[0].AnnexB) == 6+4+4*bigFragment+1,
				"large access unit length was %d", len(frames[0].AnnexB))
		}
		// A legal duplicate is a no-op: it does not consume a slot, so a full
		// queue still accepts exactly the packets it was missing.
		duplicates := newTestPlayout(t, 3)
		dupAU := auSpecs(400, playoutBaseTS, auTestAUD, auTestSEI, auTestIDR)
		c.Check(pushSpecs(duplicates, 0, dupAU[:2]) == nil, "buffering duplicate test access unit failed")
		dupRaw := auTestRTP(auTestSSRC, auTestPT, dupAU[0].seq, dupAU[0].ts, dupAU[0].marker, dupAU[0].payload)
		c.Check(duplicates.Push(dupRaw, 0) == nil, "legal duplicate returned an error")
		c.Check(duplicates.packetCount == 2, "duplicate consumed a buffered slot")

		dupEnd := auTestRTP(auTestSSRC, auTestPT, dupAU[2].seq, dupAU[2].ts, true, dupAU[2].payload)
		c.Check(duplicates.Push(dupEnd, 0) == nil, "duplicate stole the slot needed by the last fragment")

		frames = duplicates.Advance(playoutDue(playoutBaseTS))
		c.Check(len(frames) == 1 && bytes.Equal(frames[0].AnnexB, annexBStream(auTestAUD, auTestSEI, auTestIDR)),
			"duplicate packet duplicated NAL units: %x", frames)

		// Foreign or malformed datagrams are rejected without touching state.
		guarded := newTestPlayout(t, 8)
		goodAU := auSpecs(600, playoutBaseTS, auTestAUD, auTestIDR)
		c.Check(pushSpecs(guarded, 0, goodAU[:1]) == nil, "buffering guarded access unit failed")

		c.Check(guarded.Push(auTestRTP(auTestSSRC+1, auTestPT, 601, playoutBaseTS, true, auTestIDR), 0) != nil,
			"foreign SSRC was accepted")
		c.Check(guarded.Push(auTestRTP(auTestSSRC, auTestPT+1, 601, playoutBaseTS, true, auTestIDR), 0) != nil,
			"foreign payload type was accepted")
		c.Check(guarded.Push([]byte{0x80, auTestPT, 0x00}, 0) != nil, "truncated RTP datagram was accepted")
		c.Check(guarded.Push(auTestRTP(auTestSSRC, auTestPT, 601, playoutBaseTS, true, []byte{0x7c}), 0) != nil,
			"malformed FU-A payload was accepted")

		badVersion := auTestRTP(auTestSSRC, auTestPT, 601, playoutBaseTS, true, auTestIDR)
		badVersion[0] = 0x40 // version 1
		c.Check(guarded.Push(badVersion, 0) != nil, "non version 2 packet was accepted")

		// A timestamp that maps to a negative media offset is refused.
		c.Check(guarded.Push(auTestRTP(auTestSSRC, auTestPT, 602, playoutBaseTS-1, true, auTestIDR), 0) != nil,
			"negative media offset was accepted")

		c.Check(pushSpecs(guarded, 0, goodAU[1:]) == nil, "valid fragment was rejected after invalid ones")
		frames = guarded.Advance(playoutDue(playoutBaseTS))
		c.Check(len(frames) == 1 && bytes.Equal(frames[0].AnnexB, annexBStream(auTestAUD, auTestIDR)),
			"rejected packets changed buffered content: %x", frames)

		// The datagram is copied: mutating raw after Push must not show up.
		owned := newTestPlayout(t, 8)
		raw := auTestRTP(auTestSSRC, auTestPT, 700, playoutBaseTS, true, auTestIDR)
		expected := annexBStream(auTestAUD, auTestIDR)
		c.Check(owned.Push(auTestRTP(auTestSSRC, auTestPT, 699, playoutBaseTS, false, auTestAUD), 0) == nil,
			"buffering the AUD failed")
		c.Check(owned.Push(raw, 0) == nil, "buffering the copied payload failed")
		for i := range raw {
			raw[i] = 0xee
		}
		frames = owned.Advance(playoutDue(playoutBaseTS))
		c.Check(len(frames) == 1 && bytes.Equal(frames[0].AnnexB, expected),
			"input ownership was not preserved: %x", frames)
	})
}

func TestH264Recovery(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Until the first IDR, complete non IDR access units are consumed but
		// not delivered.
		playout := newTestPlayout(t, 32)

		preIDR := auSpecs(100, playoutBaseTS, auTestAUD, auTestNonIDR)
		c.Check(pushSpecs(playout, 0, preIDR) == nil, "buffering pre IDR access unit failed")
		c.Check(len(playout.Advance(playoutDue(playoutBaseTS))) == 0,
			"non IDR access unit was delivered before the first IDR")

		idrTS := playoutBaseTS + 9000
		idrAU := auSpecs(102, idrTS, auTestAUD, auTestIDR)
		c.Check(pushSpecs(playout, 0, idrAU) == nil, "buffering IDR access unit failed")
		frames := playout.Advance(playoutDue(idrTS))
		c.Check(len(frames) == 1 && frames[0].Timestamp == idrTS &&
			bytes.Equal(frames[0].AnnexB, annexBStream(auTestAUD, auTestIDR)),
			"IDR access unit was not delivered")

		nonIDRTS := playoutBaseTS + 18000
		c.Check(pushSpecs(playout, 0, auSpecs(104, nonIDRTS, auTestAUD, auTestNonIDR)) == nil,
			"buffering post IDR access unit failed")
		frames = playout.Advance(playoutDue(nonIDRTS))
		c.Check(len(frames) == 1 && frames[0].Timestamp == nonIDRTS,
			"non IDR access unit after IDR was not delivered")

		// Dropping an incomplete access unit returns the queue to waiting for IDR.
		incompleteTS := nonIDRTS + 9000
		c.Check(pushSpecs(playout, 0, auSpecs(106, incompleteTS, auTestAUD, auTestSEI, auTestIDR)[:2]) == nil,
			"buffering incomplete access unit failed")
		c.Check(len(playout.Advance(playoutDue(incompleteTS))) == 0, "incomplete access unit was delivered")

		lostTS := incompleteTS + 9000
		c.Check(pushSpecs(playout, 0, auSpecs(109, lostTS, auTestAUD, auTestNonIDR)) == nil,
			"buffering non IDR after loss failed")
		c.Check(len(playout.Advance(playoutDue(lostTS))) == 0,
			"non IDR was delivered after an incomplete access unit")

		recoveryTS := lostTS + 9000
		c.Check(pushSpecs(playout, 0, auSpecs(111, recoveryTS, auTestAUD, auTestIDR)) == nil,
			"buffering recovery IDR failed")
		c.Check(len(playout.Advance(playoutDue(recoveryTS))) == 1, "recovery IDR was not delivered")

		resumeTS := recoveryTS + 9000
		c.Check(pushSpecs(playout, 0, auSpecs(113, resumeTS, auTestAUD, auTestNonIDR)) == nil,
			"buffering non IDR after recovery failed")
		c.Check(len(playout.Advance(playoutDue(resumeTS))) == 1, "non IDR was not delivered after recovery")

		// A sequence gap against the last processed access unit also invalidates
		// the reference state, even when no packet was ever seen for the gap.
		gapped := newTestPlayout(t, 32)
		gapIDR := auSpecs(200, playoutBaseTS, auTestAUD, auTestIDR)
		c.Check(pushSpecs(gapped, 0, gapIDR) == nil, "buffering gap test IDR failed")
		c.Check(len(gapped.Advance(playoutDue(playoutBaseTS))) == 1, "gap test IDR was not delivered")

		gapTS := playoutBaseTS + 9000
		c.Check(pushSpecs(gapped, 0, auSpecs(205, gapTS, auTestAUD, auTestNonIDR)) == nil,
			"buffering gapped access unit failed")
		c.Check(len(gapped.Advance(playoutDue(gapTS))) == 0,
			"gapped non IDR was delivered despite the sequence hole")

		afterGapTS := gapTS + 9000
		c.Check(pushSpecs(gapped, 0, auSpecs(207, afterGapTS, auTestAUD, auTestNonIDR)) == nil,
			"buffering non IDR after gap failed")
		c.Check(len(gapped.Advance(playoutDue(afterGapTS))) == 0,
			"reference state was not invalidated by the sequence hole")

		gapRecoveryTS := afterGapTS + 9000
		c.Check(pushSpecs(gapped, 0, auSpecs(209, gapRecoveryTS, auTestAUD, auTestIDR)) == nil,
			"buffering gap recovery IDR failed")
		c.Check(len(gapped.Advance(playoutDue(gapRecoveryTS))) == 1, "gap recovery IDR was not delivered")

		// An earlier access unit that arrives late still plays before the later one.
		ordered := newTestPlayout(t, 32)
		orderIDR := auSpecs(300, playoutBaseTS, auTestAUD, auTestIDR)
		c.Check(pushSpecs(ordered, 0, orderIDR) == nil, "buffering order test IDR failed")
		c.Check(len(ordered.Advance(playoutDue(playoutBaseTS))) == 1, "order test IDR was not delivered")

		laterTS := playoutBaseTS + 18000
		earlierTS := playoutBaseTS + 9000
		c.Check(pushSpecs(ordered, 0, auSpecs(304, laterTS, auTestAUD, auTestNonIDR)) == nil,
			"buffering the later access unit failed")
		c.Check(pushSpecs(ordered, 0, auSpecs(302, earlierTS, auTestAUD, auTestNonIDR)) == nil,
			"buffering the earlier access unit failed")

		frames = ordered.Advance(playoutDue(laterTS))
		c.Check(len(frames) == 2, "out of order access units produced %d frames", len(frames))
		if len(frames) == 2 {
			c.Check(frames[0].Timestamp == earlierTS && frames[1].Timestamp == laterTS,
				"frames were not ordered by media time: %v", frameTimestamps(frames))
		}

		// An access unit that was consumed for good cannot be revived by a late
		// fragment, even when that fragment would have completed it.
		revive := newTestPlayout(t, 16)
		reviveTS := playoutBaseTS
		reviveAU := auSpecs(560, reviveTS, auTestAUD, auTestSEI, auTestIDR)
		c.Check(pushSpecs(revive, 0, reviveAU[:2]) == nil, "buffering the revivable access unit failed")
		c.Check(len(revive.Advance(playoutDue(reviveTS))) == 0, "incomplete access unit was delivered")

		reviveRaw := auTestRTP(auTestSSRC, auTestPT, reviveAU[2].seq, reviveAU[2].ts, true, reviveAU[2].payload)
		c.Check(revive.Push(reviveRaw, playoutDue(reviveTS)) != nil,
			"late fragment revived a consumed access unit")
		c.Check(len(revive.Advance(playoutDue(reviveTS))) == 0, "revived access unit was delivered")

		// The next complete IDR is still delivered, so the failed revival did not
		// wedge the queue.
		reviveIDRTS := reviveTS + 9000
		c.Check(pushSpecs(revive, 0, auSpecs(563, reviveIDRTS, auTestAUD, auTestIDR)) == nil,
			"buffering the access unit after the failed revival failed")
		c.Check(len(revive.Advance(playoutDue(reviveIDRTS))) == 1,
			"the access unit after the failed revival was not delivered")

		// Sequence numbers and timestamps wrap together. baseTimestamp sits just
		// below 2^32 and the first access unit crosses the 16 bit sequence wrap.
		const wrapBase = uint32(0xFFFFFF00)
		wrapped, err := NewH264Playout(auTestSSRC, auTestPT, wrapBase, time.Second, time.Second, 16)
		c.Check(err == nil, "wrapped playout construction failed: %v", err)

		wrapAU := []auSpec{
			{seq: 65534, ts: wrapBase, payload: auTestAUD},
			{seq: 65535, ts: wrapBase, payload: auTestSEI},
			{seq: 0, ts: wrapBase, marker: true, payload: auTestIDR},
		}
		c.Check(pushSpecs(wrapped, 0, wrapAU) == nil, "buffering wrapped access unit failed")

		wrapDue := 2 * time.Second
		frames = wrapped.Advance(wrapDue)
		c.Check(len(frames) == 1 && frames[0].Timestamp == wrapBase &&
			bytes.Equal(frames[0].AnnexB, annexBStream(auTestAUD, auTestSEI, auTestIDR)),
			"access unit across the sequence wrap was not delivered")

		nextWrapTS := uint32(0x00000100)
		nextWrapDue := wrapDue + time.Duration(512)*time.Second/90000
		c.Check(pushSpecs(wrapped, wrapDue, auSpecs(1, nextWrapTS, auTestAUD, auTestNonIDR)) == nil,
			"buffering access unit across the timestamp wrap failed")
		frames = wrapped.Advance(nextWrapDue)
		c.Check(len(frames) == 1 && frames[0].Timestamp == nextWrapTS,
			"access unit across the timestamp wrap was not delivered")
		if len(frames) == 1 {
			c.Check(frames[0].Due == nextWrapDue, "wrapped frame due was %v, want %v", frames[0].Due, nextWrapDue)
		}

		// A late fragment of an already consumed access unit cannot revive it or
		// roll the reference state back.
		lateRaw := auTestRTP(auTestSSRC, auTestPT, 65535, wrapBase, false, auTestSEI)
		c.Check(wrapped.Push(lateRaw, nextWrapDue) != nil, "late fragment of a processed access unit was accepted")

		afterLateTS := nextWrapTS + 9000
		c.Check(pushSpecs(wrapped, nextWrapDue, auSpecs(3, afterLateTS, auTestAUD, auTestNonIDR)) == nil,
			"buffering access unit after a late fragment failed")
		c.Check(len(wrapped.Advance(nextWrapDue+time.Second)) == 1,
			"late fragment rolled the reference state back")

		// Reset drops the queue, the frontier and the reference state while
		// keeping the construction parameters.
		beforeResetTS := playoutBaseTS + 9000
		resettable := newTestPlayout(t, 16)
		baseFrameTS := playoutBaseTS
		c.Check(pushSpecs(resettable, 0, auSpecs(400, baseFrameTS, auTestAUD, auTestIDR)) == nil,
			"buffering reset test IDR failed")
		c.Check(len(resettable.Advance(playoutDue(baseFrameTS))) == 1, "reset test IDR was not delivered")

		c.Check(pushSpecs(resettable, 0, auSpecs(402, beforeResetTS, auTestAUD, auTestSEI)) == nil,
			"buffering reset test fragment failed")
		resettable.Reset()

		c.Check(len(resettable.Advance(playoutDue(beforeResetTS))) == 0, "Reset did not clear the queue")

		afterResetTS := playoutBaseTS + 18000
		c.Check(pushSpecs(resettable, 0, auSpecs(403, afterResetTS, auTestAUD, auTestNonIDR)) == nil,
			"buffering post reset non IDR failed")
		c.Check(len(resettable.Advance(playoutDue(afterResetTS))) == 0,
			"Reset did not return the queue to waiting for IDR")

		resetIDRTS := playoutBaseTS + 27000
		c.Check(pushSpecs(resettable, 0, auSpecs(405, resetIDRTS, auTestAUD, auTestIDR)) == nil,
			"buffering post reset IDR failed")
		frames = resettable.Advance(playoutDue(resetIDRTS))
		c.Check(len(frames) == 1 && frames[0].Timestamp == resetIDRTS, "post reset IDR was not delivered")
		if len(frames) == 1 {
			c.Check(frames[0].Due == playoutDue(resetIDRTS),
				"Reset changed the timing parameters: due %v", frames[0].Due)
		}

		// Reset also clears the processed frontier: the base timestamp, which was
		// consumed before Reset, can be accepted again.
		frontier := newTestPlayout(t, 8)
		highTS := playoutBaseTS + 27000
		c.Check(pushSpecs(frontier, 0, auSpecs(500, highTS, auTestAUD, auTestIDR)) == nil,
			"buffering the pre Reset access unit failed")
		c.Check(len(frontier.Advance(playoutDue(highTS))) == 1, "pre Reset access unit was not delivered")
		c.Check(frontier.Push(auTestRTP(auTestSSRC, auTestPT, 502, playoutBaseTS, true, auTestIDR), 0) != nil,
			"packet before the frontier was accepted")

		frontier.Reset()
		c.Check(pushSpecs(frontier, 0, auSpecs(503, playoutBaseTS, auTestAUD, auTestIDR)) == nil,
			"Reset did not clear the processed frontier")
		c.Check(len(frontier.Advance(playoutDue(playoutBaseTS))) == 1,
			"access unit at the base timestamp was not delivered after Reset")
	})
}

// end of playout tests
