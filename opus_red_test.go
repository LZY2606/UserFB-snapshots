// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package rtp

import (
	"bytes"
	"encoding/binary"
	"errors"
	"testing"

	"github.com/pion/rtp/task_review/taskcheck"
)

// parsedREDTestBlock is one RFC 2198 redundant block decoded independently
// from the wire bytes.
type parsedREDTestBlock struct {
	payloadType uint8
	offset      uint16
	length      uint16
	data        []byte
}

// parsedREDTestPacket is a fully hand-decoded RTP/RED packet; none of the
// production unmarshalling code is used.
type parsedREDTestPacket struct {
	padding        bool
	extension      bool
	marker         bool
	payloadType    uint8
	sequenceNumber uint16
	timestamp      uint32
	ssrc           uint32
	extProfile     uint16
	extIDs         []uint8
	extPayloads    [][]byte
	redundant      []parsedREDTestBlock
	primaryPT      uint8
	primary        []byte
}

func parseREDTestPacket(raw []byte) (*parsedREDTestPacket, error) {
	if len(raw) < 12 {
		return nil, errors.New("packet shorter than fixed RTP header")
	}
	if raw[0]>>6 != 2 {
		return nil, errors.New("unexpected RTP version")
	}
	p := &parsedREDTestPacket{}
	p.padding = raw[0]&0x20 != 0
	p.extension = raw[0]&0x10 != 0
	csrcCount := int(raw[0] & 0x0F)
	p.marker = raw[1]&0x80 != 0
	p.payloadType = raw[1] & 0x7F
	p.sequenceNumber = binary.BigEndian.Uint16(raw[2:4])
	p.timestamp = binary.BigEndian.Uint32(raw[4:8])
	p.ssrc = binary.BigEndian.Uint32(raw[8:12])

	pos := 12 + 4*csrcCount
	if p.extension {
		if len(raw) < pos+4 {
			return nil, errors.New("truncated extension header")
		}
		p.extProfile = binary.BigEndian.Uint16(raw[pos : pos+2])
		extWords := int(binary.BigEndian.Uint16(raw[pos+2 : pos+4]))
		extEnd := pos + 4 + extWords*4
		if len(raw) < extEnd {
			return nil, errors.New("truncated extension payload")
		}
		switch p.extProfile {
		case ExtensionProfileOneByte:
			for at := pos + 4; at < extEnd; {
				b := raw[at]
				at++
				if b == 0 { // padding
					continue
				}
				id := b >> 4
				size := int(b&0x0F) + 1
				if id == 0x0F || at+size > extEnd {
					return nil, errors.New("bad one-byte extension")
				}
				data := make([]byte, size)
				copy(data, raw[at:at+size])
				p.extIDs = append(p.extIDs, id)
				p.extPayloads = append(p.extPayloads, data)
				at += size
			}
		case ExtensionProfileTwoByte:
			for at := pos + 4; at < extEnd; {
				id := raw[at]
				at++
				if id == 0 {
					continue
				}
				size := int(raw[at])
				at++
				if at+size > extEnd {
					return nil, errors.New("bad two-byte extension")
				}
				data := make([]byte, size)
				copy(data, raw[at:at+size])
				p.extIDs = append(p.extIDs, id)
				p.extPayloads = append(p.extPayloads, data)
				at += size
			}
		default:
			data := make([]byte, extWords*4)
			copy(data, raw[pos+4:extEnd])
			p.extIDs = append(p.extIDs, 0)
			p.extPayloads = append(p.extPayloads, data)
		}
		pos = extEnd
	}

	payload := raw[pos:]
	i := 0
	for {
		if i >= len(payload) {
			return nil, errors.New("RED payload ended before primary header")
		}
		b := payload[i]
		if b&0x80 != 0 {
			p.primaryPT = b & 0x7F
			i++

			break
		}
		if i+4 > len(payload) {
			return nil, errors.New("truncated RED block header")
		}
		block := parsedREDTestBlock{
			payloadType: b & 0x7F,
			offset:      uint16(payload[i+1])<<6 | uint16(payload[i+2])>>2,
			length:      uint16(payload[i+2]&0x03)<<8 | uint16(payload[i+3]),
		}
		p.redundant = append(p.redundant, block)
		i += 4
	}

	dataPos := i
	for idx := range p.redundant {
		end := dataPos + int(p.redundant[idx].length)
		if end > len(payload) {
			return nil, errors.New("RED block data overruns payload")
		}
		data := make([]byte, p.redundant[idx].length)
		copy(data, payload[dataPos:end])
		p.redundant[idx].data = data
		dataPos = end
	}
	primary := make([]byte, len(payload)-dataPos)
	copy(primary, payload[dataPos:])
	p.primary = primary

	return p, nil
}

func mustMarshalRED(t *testing.T, pkt *Packet) []byte {
	t.Helper()
	raw, err := pkt.Marshal()
	if err != nil {
		t.Fatalf("marshal RTP packet: %v", err)
	}

	return raw
}

func mustParseRED(t *testing.T, raw []byte) *parsedREDTestPacket {
	t.Helper()
	pkt, err := parseREDTestPacket(raw)
	if err != nil {
		t.Fatalf("independent RED parse failed: %v", err)
	}

	return pkt
}

func makeOpusFrame(b byte, size int) []byte {
	frame := make([]byte, size)
	for i := range frame {
		frame[i] = b
	}

	return frame
}

// TestTaskOpusREDPacketLayout checks primary-only packets, up to two redundant
// frames, oldest-first wire order, every header field and the payload bytes.
func TestTaskOpusREDPacketLayout(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		p, err := NewOpusREDPacketizer(1200, 112, 111, 7, NewFixedSequencer(100), 48000,
			WithOpusREDTimestamp(1000))
		c.Check(err == nil, "constructor error: %v", err)

		frameA := []byte{0xA1, 0xA2, 0xA3}
		frameB := []byte{0xB1, 0xB2, 0xB3}
		frameC := []byte{0xC1, 0xC2, 0xC3}
		frameD := []byte{0xD1, 0xD2, 0xD3}

		pkt1, err := p.Packetize(frameA, 960)
		c.Check(err == nil, "frame A error: %v", err)
		raw1 := mustMarshalRED(t, pkt1)
		got1 := mustParseRED(t, raw1)
		c.Check(got1.payloadType == 112, "outer PT = %d, want 112", got1.payloadType)
		c.Check(got1.primaryPT == 111, "primary block PT = %d, want 111", got1.primaryPT)
		c.Check(got1.sequenceNumber == 100, "seq = %d, want 100", got1.sequenceNumber)
		c.Check(got1.timestamp == 1000, "ts = %d, want 1000", got1.timestamp)
		c.Check(got1.ssrc == 7, "ssrc = %d, want 7", got1.ssrc)
		c.Check(got1.marker, "marker bit must be set")
		c.Check(len(got1.redundant) == 0, "first packet must carry no redundancy, got %d blocks", len(got1.redundant))
		c.Check(bytes.Equal(got1.primary, frameA), "primary bytes = %x, want %x", got1.primary, frameA)
		c.Check(raw1[12] == 0x80|111, "primary header byte = %#x, want %#x", raw1[12], 0x80|111)
		c.Check(len(raw1) == 12+1+3, "primary-only packet size = %d, want %d", len(raw1), 12+1+3)

		pkt2, err := p.Packetize(frameB, 960)
		c.Check(err == nil, "frame B error: %v", err)
		got2 := mustParseRED(t, mustMarshalRED(t, pkt2))
		c.Check(got2.sequenceNumber == 101, "seq = %d, want 101", got2.sequenceNumber)
		c.Check(got2.timestamp == 1960, "ts = %d, want 1960", got2.timestamp)
		c.Check(len(got2.redundant) == 1, "redundant blocks = %d, want 1", len(got2.redundant))
		if len(got2.redundant) == 1 {
			blk := got2.redundant[0]
			c.Check(blk.payloadType == 111, "block PT = %d, want 111", blk.payloadType)
			c.Check(blk.offset == 960, "block offset = %d, want 960", blk.offset)
			c.Check(blk.length == 3, "block length = %d, want 3", blk.length)
			c.Check(bytes.Equal(blk.data, frameA), "block data = %x, want frame A %x", blk.data, frameA)
			c.Check(got2.timestamp-uint32(blk.offset) == 1000, "recovered original ts = %d, want 1000", got2.timestamp-uint32(blk.offset))
		}
		c.Check(bytes.Equal(got2.primary, frameB), "primary bytes = %x, want %x", got2.primary, frameB)

		pkt3, err := p.Packetize(frameC, 960)
		c.Check(err == nil, "frame C error: %v", err)
		got3 := mustParseRED(t, mustMarshalRED(t, pkt3))
		c.Check(got3.sequenceNumber == 102, "seq = %d, want 102", got3.sequenceNumber)
		c.Check(got3.timestamp == 2920, "ts = %d, want 2920", got3.timestamp)
		c.Check(len(got3.redundant) == 2, "redundant blocks = %d, want 2", len(got3.redundant))
		if len(got3.redundant) == 2 {
			// Wire order must be oldest first: A then B.
			c.Check(bytes.Equal(got3.redundant[0].data, frameA), "first block data = %x, want A", got3.redundant[0].data)
			c.Check(got3.redundant[0].offset == 1920, "first block offset = %d, want 1920", got3.redundant[0].offset)
			c.Check(got3.redundant[0].length == 3, "first block length = %d, want 3", got3.redundant[0].length)
			c.Check(got3.timestamp-uint32(got3.redundant[0].offset) == 1000, "recovered A ts = %d, want 1000", got3.timestamp-uint32(got3.redundant[0].offset))
			c.Check(bytes.Equal(got3.redundant[1].data, frameB), "second block data = %x, want B", got3.redundant[1].data)
			c.Check(got3.redundant[1].offset == 960, "second block offset = %d, want 960", got3.redundant[1].offset)
			c.Check(got3.redundant[1].length == 3, "second block length = %d, want 3", got3.redundant[1].length)
			c.Check(got3.timestamp-uint32(got3.redundant[1].offset) == 1960, "recovered B ts = %d, want 1960", got3.timestamp-uint32(got3.redundant[1].offset))
		}
		c.Check(bytes.Equal(got3.primary, frameC), "primary bytes = %x, want %x", got3.primary, frameC)

		pkt4, err := p.Packetize(frameD, 960)
		c.Check(err == nil, "frame D error: %v", err)
		got4 := mustParseRED(t, mustMarshalRED(t, pkt4))
		c.Check(got4.sequenceNumber == 103, "seq = %d, want 103", got4.sequenceNumber)
		c.Check(got4.timestamp == 3880, "ts = %d, want 3880", got4.timestamp)
		c.Check(len(got4.redundant) == 2, "redundant blocks = %d, still capped at 2", len(got4.redundant))
		if len(got4.redundant) == 2 {
			// A has aged out of the two-frame window: B oldest, then C.
			c.Check(bytes.Equal(got4.redundant[0].data, frameB), "first block data = %x, want B", got4.redundant[0].data)
			c.Check(got4.redundant[0].offset == 1920, "first block offset = %d, want 1920", got4.redundant[0].offset)
			c.Check(bytes.Equal(got4.redundant[1].data, frameC), "second block data = %x, want C", got4.redundant[1].data)
			c.Check(got4.redundant[1].offset == 960, "second block offset = %d, want 960", got4.redundant[1].offset)
		}
		c.Check(bytes.Equal(got4.primary, frameD), "primary bytes = %x, want %x", got4.primary, frameD)
	})
}

// TestTaskOpusREDDoubleWraparound drives the timestamp across the 32-bit
// boundary twice: redundant offsets stay correct and expired frames never
// resurrect once their unwrapped age exceeds the 14-bit range.
func TestTaskOpusREDDoubleWraparound(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		p, err := NewOpusREDPacketizer(1200, 96, 97, 11, NewFixedSequencer(1), 48000,
			WithOpusREDTimestamp(0xFFFFF800))
		c.Check(err == nil, "constructor error: %v", err)

		frameA := makeOpusFrame(0xAA, 4)
		frameB := makeOpusFrame(0xBB, 4)
		frameC := makeOpusFrame(0xCC, 4)
		frameD := makeOpusFrame(0xDD, 4)
		frameE := makeOpusFrame(0xEE, 4)

		pktA, err := p.Packetize(frameA, 2048)
		c.Check(err == nil, "frame A error: %v", err)
		gotA := mustParseRED(t, mustMarshalRED(t, pktA))
		c.Check(gotA.timestamp == 0xFFFFF800, "A ts = %#x, want 0xFFFFF800", gotA.timestamp)

		// First 32-bit wraparound happens between A and B.
		pktB, err := p.Packetize(frameB, 2048)
		c.Check(err == nil, "frame B error: %v", err)
		gotB := mustParseRED(t, mustMarshalRED(t, pktB))
		c.Check(gotB.timestamp == 0, "B ts = %#x, want 0", gotB.timestamp)
		c.Check(len(gotB.redundant) == 1, "B blocks = %d, want 1", len(gotB.redundant))
		if len(gotB.redundant) == 1 {
			c.Check(gotB.redundant[0].offset == 2048, "B block offset = %d, want 2048", gotB.redundant[0].offset)
			c.Check(gotB.timestamp-uint32(gotB.redundant[0].offset) == 0xFFFFF800,
				"recovered A ts across wrap = %#x, want 0xFFFFF800", gotB.timestamp-uint32(gotB.redundant[0].offset))
			c.Check(bytes.Equal(gotB.redundant[0].data, frameA), "B block data = %x, want A", gotB.redundant[0].data)
		}

		pktC, err := p.Packetize(frameC, 2048)
		c.Check(err == nil, "frame C error: %v", err)
		gotC := mustParseRED(t, mustMarshalRED(t, pktC))
		c.Check(gotC.timestamp == 0x800, "C ts = %#x, want 0x800", gotC.timestamp)
		c.Check(len(gotC.redundant) == 2, "C blocks = %d, want 2", len(gotC.redundant))
		if len(gotC.redundant) == 2 {
			c.Check(gotC.redundant[0].offset == 4096, "C first offset = %d, want 4096", gotC.redundant[0].offset)
			c.Check(gotC.timestamp-uint32(gotC.redundant[0].offset) == 0xFFFFF800,
				"recovered A ts = %#x, want 0xFFFFF800", gotC.timestamp-uint32(gotC.redundant[0].offset))
			c.Check(gotC.redundant[1].offset == 2048, "C second offset = %d, want 2048", gotC.redundant[1].offset)
			c.Check(gotC.timestamp-uint32(gotC.redundant[1].offset) == 0,
				"recovered B ts = %#x, want 0", gotC.timestamp-uint32(gotC.redundant[1].offset))
		}

		// Advance a full cycle minus the clock already spent, crossing the
		// 32-bit boundary a second time; every old frame is now older than 2^14.
		p.SkipSamples(0xFFFFF000)

		pktD, err := p.Packetize(frameD, 2048)
		c.Check(err == nil, "frame D error: %v", err)
		gotD := mustParseRED(t, mustMarshalRED(t, pktD))
		c.Check(gotD.timestamp == 0, "D ts = %d, want 0", gotD.timestamp)
		c.Check(len(gotD.redundant) == 0,
			"expired frames must not resurrect after a full cycle, got %d blocks", len(gotD.redundant))
		c.Check(bytes.Equal(gotD.primary, frameD), "D primary = %x, want frame D", gotD.primary)

		pktE, err := p.Packetize(frameE, 2048)
		c.Check(err == nil, "frame E error: %v", err)
		gotE := mustParseRED(t, mustMarshalRED(t, pktE))
		c.Check(gotE.timestamp == 0x800, "E ts = %#x, want 0x800", gotE.timestamp)
		c.Check(len(gotE.redundant) == 1, "E blocks = %d, want 1", len(gotE.redundant))
		if len(gotE.redundant) == 1 {
			c.Check(gotE.redundant[0].offset == 2048, "E block offset = %d, want 2048", gotE.redundant[0].offset)
			c.Check(gotE.timestamp-uint32(gotE.redundant[0].offset) == 0,
				"recovered D ts after double wrap = %d, want 0", gotE.timestamp-uint32(gotE.redundant[0].offset))
			c.Check(bytes.Equal(gotE.redundant[0].data, frameD), "E block data = %x, want D", gotE.redundant[0].data)
		}
		c.Check(bytes.Equal(gotE.primary, frameE), "E primary = %x, want frame E", gotE.primary)
	})
}

// TestTaskOpusREDOffsetBoundary pins the 14-bit timestamp offset inclusion
// rule: age 2^14-1 still travels, age 2^14 is expired.
func TestTaskOpusREDOffsetBoundary(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		p, err := NewOpusREDPacketizer(1200, 96, 97, 1, NewFixedSequencer(7), 48000,
			WithOpusREDTimestamp(0))
		c.Check(err == nil, "constructor error: %v", err)

		frameA := makeOpusFrame(0x11, 2)
		frameB := makeOpusFrame(0x22, 2)
		frameC := makeOpusFrame(0x33, 2)

		_, err = p.Packetize(frameA, 1) // A sent at clock 0, clock advances to 1
		c.Check(err == nil, "frame A error: %v", err)
		p.SkipSamples(16382) // clock now 16383: A is exactly 2^14-1 ticks old

		pktB, err := p.Packetize(frameB, 1)
		c.Check(err == nil, "frame B error: %v", err)
		gotB := mustParseRED(t, mustMarshalRED(t, pktB))
		c.Check(gotB.timestamp == 16383, "B ts = %d, want 16383", gotB.timestamp)
		c.Check(len(gotB.redundant) == 1, "B blocks = %d, want 1", len(gotB.redundant))
		if len(gotB.redundant) == 1 {
			c.Check(gotB.redundant[0].offset == redMaxTimestampOffset,
				"offset = %d, want max %d", gotB.redundant[0].offset, redMaxTimestampOffset)
			c.Check(bytes.Equal(gotB.redundant[0].data, frameA), "B block data = %x, want A", gotB.redundant[0].data)
		}

		// Clock now 16384: A is 2^14 ticks old and must be dropped, while the
		// one-tick-old B still travels.
		pktC, err := p.Packetize(frameC, 1)
		c.Check(err == nil, "frame C error: %v", err)
		gotC := mustParseRED(t, mustMarshalRED(t, pktC))
		c.Check(gotC.timestamp == 16384, "C ts = %d, want 16384", gotC.timestamp)
		c.Check(len(gotC.redundant) == 1, "C blocks = %d, want only B (A expired at 2^14)", len(gotC.redundant))
		if len(gotC.redundant) == 1 {
			c.Check(gotC.redundant[0].offset == 1, "B offset at C = %d, want 1", gotC.redundant[0].offset)
			c.Check(gotC.timestamp-uint32(gotC.redundant[0].offset) == 16383,
				"recovered B ts = %d, want 16383", gotC.timestamp-uint32(gotC.redundant[0].offset))
			c.Check(bytes.Equal(gotC.redundant[0].data, frameB), "C block data = %x, want B", gotC.redundant[0].data)
		}
		c.Check(bytes.Equal(gotC.primary, frameC), "C primary = %x, want C", gotC.primary)
	})
}

// TestTaskOpusREDHeaderExtensionMTU verifies the MTU audit counts the real
// serialized packet including the enabled header extension, and that the
// extension bytes themselves are correctly laid out.
func TestTaskOpusREDHeaderExtensionMTU(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		const frameSize = 8
		// Two-redundancy packet without extension: 12 + 1 + 2*4 + 3*8 = 45 <= 51.
		const mtu = 51

		newP := func(ext bool) *OpusREDPacketizer {
			p, err := NewOpusREDPacketizer(mtu, 112, 111, 9, NewFixedSequencer(40), 48000,
				WithOpusREDTimestamp(500))
			c.Check(err == nil, "constructor error: %v", err)
			if ext {
				p.EnableAbsSendTime(1)
			}

			return p
		}

		frames := [][]byte{makeOpusFrame(0x01, frameSize), makeOpusFrame(0x02, frameSize), makeOpusFrame(0x03, frameSize)}

		plain := newP(false)
		var plainRaw [3][]byte
		for i, f := range frames {
			pkt, err := plain.Packetize(f, 960)
			c.Check(err == nil, "plain packetize error: %v", err)
			plainRaw[i] = mustMarshalRED(t, pkt)
		}
		gotPlain := mustParseRED(t, plainRaw[2])
		c.Check(!gotPlain.extension, "plain packet must not set the extension bit")
		c.Check(len(gotPlain.redundant) == 2, "plain blocks = %d, want 2", len(gotPlain.redundant))
		c.Check(len(plainRaw[2]) == 45, "plain packet size = %d, want 45", len(plainRaw[2]))
		c.Check(len(plainRaw[2]) <= mtu, "plain packet exceeds MTU")

		withExt := newP(true)
		var extRaw [3][]byte
		for i, f := range frames {
			pkt, err := withExt.Packetize(f, 960)
			c.Check(err == nil, "extension packetize error: %v", err)
			extRaw[i] = mustMarshalRED(t, pkt)
		}
		gotExt := mustParseRED(t, extRaw[2])
		c.Check(gotExt.extension, "extension bit must be set")
		c.Check(gotExt.extProfile == ExtensionProfileOneByte, "ext profile = %#x, want 0xBEDE", gotExt.extProfile)
		c.Check(len(gotExt.extIDs) == 1 && gotExt.extIDs[0] == 1, "ext ids = %v, want [1]", gotExt.extIDs)
		c.Check(len(gotExt.extPayloads) == 1 && len(gotExt.extPayloads[0]) == 3,
			"abs-send-time payload length = %d, want 3", len(gotExt.extPayloads))
		// Extension costs 8 serialized bytes (4-byte header + 4-byte padded data):
		// two redundancies would be 53 bytes > 51, one redundancy is 41 bytes.
		// Candidates are probed newest first: B fits at 41 bytes, adding A would
		// reach 53 bytes, so the single surviving block is the newer frame B.
		c.Check(len(gotExt.redundant) == 1, "extension packet blocks = %d, want 1", len(gotExt.redundant))
		c.Check(len(extRaw[2]) == 41, "extension packet size = %d, want 41", len(extRaw[2]))
		c.Check(len(extRaw[2]) <= mtu, "extension packet exceeds MTU")
		c.Check(bytes.Equal(gotExt.redundant[0].data, frames[1]), "surviving block should be the newer frame B")
		c.Check(gotExt.redundant[0].offset == 960, "surviving block offset = %d, want 960", gotExt.redundant[0].offset)
		c.Check(bytes.Equal(gotExt.primary, frames[2]), "primary should be frame C")

		// With the extension enabled even a primary-only packet can miss the MTU:
		// 12 + 8 (extension) + 1 + 8 = 29 > 28.
		strict, err := NewOpusREDPacketizer(28, 112, 111, 9, NewFixedSequencer(40), 48000,
			WithOpusREDTimestamp(500), WithOpusREDAbsSendTime(1))
		c.Check(err == nil, "strict constructor error: %v", err)
		_, err = strict.Packetize(makeOpusFrame(0x09, frameSize), 960)
		c.Check(errors.Is(err, ErrOpusREDMTUExceeded), "strict MTU error = %v, want ErrOpusREDMTUExceeded", err)
	})
}

// TestTaskOpusREDPrimaryRejection checks that rejected frames consume neither
// sequence numbers nor timestamp ticks and never enter the history, while
// silence is handled explicitly through SkipSamples.
func TestTaskOpusREDPrimaryRejection(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		p, err := NewOpusREDPacketizer(30, 112, 111, 5, NewFixedSequencer(100), 48000,
			WithOpusREDTimestamp(50))
		c.Check(err == nil, "constructor error: %v", err)

		_, err = p.Packetize(nil, 960)
		c.Check(errors.Is(err, ErrOpusREDEmptyPayload), "empty payload error = %v, want ErrOpusREDEmptyPayload", err)
		_, err = p.Packetize([]byte{0x01}, 0)
		c.Check(errors.Is(err, ErrOpusREDNonPositiveSamples), "zero samples error = %v, want ErrOpusREDNonPositiveSamples", err)
		// Primary-only packet would be 12 + 1 + 30 = 43 > 30.
		_, err = p.Packetize(makeOpusFrame(0x77, 30), 960)
		c.Check(errors.Is(err, ErrOpusREDMTUExceeded), "oversize primary error = %v, want ErrOpusREDMTUExceeded", err)

		// A frame longer than the 10-bit RED block length is refused outright,
		// even though the MTU here would have room for the primary packet.
		big, err := NewOpusREDPacketizer(1200, 112, 111, 5, NewFixedSequencer(200), 48000,
			WithOpusREDTimestamp(900))
		c.Check(err == nil, "big-MTU constructor error: %v", err)
		_, err = big.Packetize(makeOpusFrame(0x78, redMaxBlockLength+1), 960)
		c.Check(errors.Is(err, ErrOpusREDPayloadTooLarge), "10-bit length error = %v, want ErrOpusREDPayloadTooLarge", err)
		// The rejected frame must not advance the clock or enter the history.
		after, err := big.Packetize(makeOpusFrame(0x79, 4), 960)
		c.Check(err == nil, "frame after 10-bit rejection error: %v", err)
		gotAfter := mustParseRED(t, mustMarshalRED(t, after))
		c.Check(gotAfter.sequenceNumber == 200, "seq after length rejection = %d, want 200", gotAfter.sequenceNumber)
		c.Check(gotAfter.timestamp == 900, "ts after length rejection = %d, want 900", gotAfter.timestamp)
		c.Check(len(gotAfter.redundant) == 0, "length-rejected frame must not enter history")

		// Silence advances only the clock, then the next send uses the first
		// sequence number because every earlier attempt failed.
		p.SkipSamples(960)
		first := makeOpusFrame(0x44, 5)
		pkt1, err := p.Packetize(first, 960)
		c.Check(err == nil, "first good frame error: %v", err)
		got1 := mustParseRED(t, mustMarshalRED(t, pkt1))
		c.Check(got1.sequenceNumber == 100, "seq after failures = %d, want 100", got1.sequenceNumber)
		c.Check(got1.timestamp == 1010, "ts after SkipSamples = %d, want 1010", got1.timestamp)
		c.Check(len(got1.redundant) == 0, "rejected frames must not enter history, blocks = %d", len(got1.redundant))

		second := makeOpusFrame(0x55, 5)
		pkt2, err := p.Packetize(second, 960)
		c.Check(err == nil, "second good frame error: %v", err)
		got2 := mustParseRED(t, mustMarshalRED(t, pkt2))
		c.Check(got2.sequenceNumber == 101, "seq = %d, want 101", got2.sequenceNumber)
		c.Check(got2.timestamp == 1970, "ts = %d, want 1970", got2.timestamp)
		c.Check(len(got2.redundant) == 1, "blocks = %d, want 1", len(got2.redundant))
		if len(got2.redundant) == 1 {
			c.Check(bytes.Equal(got2.redundant[0].data, first), "history must contain the first good frame only")
		}

		// Constructor validation.
		_, err = NewOpusREDPacketizer(1200, 111, 111, 5, NewFixedSequencer(1), 48000)
		c.Check(errors.Is(err, ErrOpusREDInvalidPayloadType), "equal PT error = %v, want ErrOpusREDInvalidPayloadType", err)
		_, err = NewOpusREDPacketizer(1200, 128, 111, 5, NewFixedSequencer(1), 48000)
		c.Check(errors.Is(err, ErrOpusREDInvalidPayloadType), "8-bit RED PT error = %v, want ErrOpusREDInvalidPayloadType", err)
		_, err = NewOpusREDPacketizer(1200, 112, 128, 5, NewFixedSequencer(1), 48000)
		c.Check(errors.Is(err, ErrOpusREDInvalidPayloadType), "8-bit Opus PT error = %v, want ErrOpusREDInvalidPayloadType", err)
		_, err = NewOpusREDPacketizer(8, 112, 111, 5, NewFixedSequencer(1), 48000)
		c.Check(errors.Is(err, ErrOpusREDInvalidMTU), "small MTU error = %v, want ErrOpusREDInvalidMTU", err)
	})
}

// TestTaskOpusREDOversizedCandidateSkipped ensures a newer historical frame
// that does not fit is skipped without preventing an older fitting frame from
// being carried.
func TestTaskOpusREDOversizedCandidateSkipped(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		frameA := makeOpusFrame(0x61, 10)
		frameB := makeOpusFrame(0x62, 100)
		frameC := makeOpusFrame(0x63, 10)

		// MTU fits B's primary-only packet exactly (12+1+100 = 113): A cannot
		// ride along with B (127 > 113), but A does fit alongside C (37 <= 113).
		const mtu = 113
		p, err := NewOpusREDPacketizer(mtu, 112, 111, 3, NewFixedSequencer(9), 48000,
			WithOpusREDTimestamp(7000))
		c.Check(err == nil, "constructor error: %v", err)

		pktA, err := p.Packetize(frameA, 960)
		c.Check(err == nil, "frame A error: %v", err)
		c.Check(len(mustMarshalRED(t, pktA)) <= mtu, "frame A packet exceeds MTU")

		pktB, err := p.Packetize(frameB, 960)
		c.Check(err == nil, "frame B error: %v", err)
		rawB := mustMarshalRED(t, pktB)
		c.Check(len(rawB) == mtu, "frame B packet size = %d, want %d", len(rawB), mtu)
		gotB := mustParseRED(t, rawB)
		c.Check(len(gotB.redundant) == 0, "B cannot afford A as redundancy, blocks = %d", len(gotB.redundant))
		c.Check(bytes.Equal(gotB.primary, frameB), "B primary bytes mismatch")

		pktC, err := p.Packetize(frameC, 960)
		c.Check(err == nil, "frame C error: %v", err)
		rawC := mustMarshalRED(t, pktC)
		c.Check(len(rawC) <= mtu, "frame C packet exceeds MTU: %d > %d", len(rawC), mtu)
		gotC := mustParseRED(t, rawC)
		// Newest candidate B fails the MTU check; the walk continues and the
		// older candidate A is still accepted.
		c.Check(len(gotC.redundant) == 1, "C blocks = %d, want the older A only", len(gotC.redundant))
		if len(gotC.redundant) == 1 {
			c.Check(gotC.redundant[0].length == 10, "A block length = %d, want 10", gotC.redundant[0].length)
			c.Check(gotC.redundant[0].offset == 1920, "A block offset = %d, want 1920", gotC.redundant[0].offset)
			c.Check(bytes.Equal(gotC.redundant[0].data, frameA), "C block data = %x, want older frame A", gotC.redundant[0].data)
		}
		c.Check(bytes.Equal(gotC.primary, frameC), "C primary bytes mismatch")
		// The rejected B payload must not appear anywhere in the serialized packet.
		c.Check(!bytes.Contains(rawC, frameB), "rejected frame B leaked into packet C bytes")
	})
}

// TestTaskOpusREDInputBufferReuse verifies the packetizer copies short Opus
// payloads, so reusing the caller's input buffer cannot corrupt later packets.
func TestTaskOpusREDInputBufferReuse(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		p, err := NewOpusREDPacketizer(1200, 112, 111, 4, NewFixedSequencer(20), 48000,
			WithOpusREDTimestamp(3000))
		c.Check(err == nil, "constructor error: %v", err)

		buf := make([]byte, 6)
		for i := range buf {
			buf[i] = 0x10 + byte(i)
		}
		frameA := append([]byte{}, buf...)

		pkt1, err := p.Packetize(buf, 960)
		c.Check(err == nil, "frame A error: %v", err)
		c.Check(bytes.Equal(mustParseRED(t, mustMarshalRED(t, pkt1)).primary, frameA), "A primary mismatch")

		for i := range buf {
			buf[i] = 0x20 + byte(i)
		}
		frameB := append([]byte{}, buf...)

		pkt2, err := p.Packetize(buf, 960)
		c.Check(err == nil, "frame B error: %v", err)
		got2 := mustParseRED(t, mustMarshalRED(t, pkt2))
		c.Check(bytes.Equal(got2.primary, frameB), "B primary mismatch")
		c.Check(len(got2.redundant) == 1, "B blocks = %d, want 1", len(got2.redundant))
		if len(got2.redundant) == 1 {
			c.Check(bytes.Equal(got2.redundant[0].data, frameA),
				"redundant A was polluted by reused buffer: %x", got2.redundant[0].data)
		}

		for i := range buf {
			buf[i] = 0x30 + byte(i)
		}
		frameC := append([]byte{}, buf...)

		pkt3, err := p.Packetize(buf, 960)
		c.Check(err == nil, "frame C error: %v", err)
		got3 := mustParseRED(t, mustMarshalRED(t, pkt3))
		c.Check(bytes.Equal(got3.primary, frameC), "C primary mismatch")
		c.Check(len(got3.redundant) == 2, "C blocks = %d, want 2", len(got3.redundant))
		if len(got3.redundant) == 2 {
			c.Check(bytes.Equal(got3.redundant[0].data, frameA), "oldest block must still hold frame A: %x", got3.redundant[0].data)
			c.Check(bytes.Equal(got3.redundant[1].data, frameB), "newer block must hold frame B: %x", got3.redundant[1].data)
			for _, blk := range got3.redundant {
				c.Check(!bytes.Equal(blk.data, buf), "historical block aliases the live input buffer")
			}
		}

		// Mutate the input buffer again after all sends and re-check the last packet.
		for i := range buf {
			buf[i] = 0xFF
		}
		c.Check(bytes.Equal(got3.redundant[0].data, frameA), "post-hoc mutation corrupted frame A history")
		c.Check(bytes.Equal(got3.redundant[1].data, frameB), "post-hoc mutation corrupted frame B history")
		c.Check(bytes.Equal(got3.primary, frameC), "post-hoc mutation corrupted frame C primary")
	})
}

// TestTaskOpusREDGenerationAndReset verifies payload type transitions and
// reset invalidate historical redundancy, and that invalid reconfiguration
// leaves the current generation intact.
func TestTaskOpusREDGenerationAndReset(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		p, err := NewOpusREDPacketizer(1200, 112, 111, 6, NewFixedSequencer(30), 48000,
			WithOpusREDTimestamp(8000))
		c.Check(err == nil, "constructor error: %v", err)

		frameA := makeOpusFrame(0x81, 5)
		frameB := makeOpusFrame(0x82, 5)
		frameC := makeOpusFrame(0x83, 5)
		frameD := makeOpusFrame(0x84, 5)
		frameE := makeOpusFrame(0x85, 5)
		frameF := makeOpusFrame(0x86, 5)
		frameG := makeOpusFrame(0x87, 5)

		_, err = p.Packetize(frameA, 960)
		c.Check(err == nil, "frame A error: %v", err)
		pktB, err := p.Packetize(frameB, 960)
		c.Check(err == nil, "frame B error: %v", err)
		c.Check(len(mustParseRED(t, mustMarshalRED(t, pktB)).redundant) == 1, "B should carry A")

		// Payload type generation change: old frames cannot be reused.
		err = p.SetPayloadTypes(113, 110)
		c.Check(err == nil, "SetPayloadTypes error: %v", err)
		pktC, err := p.Packetize(frameC, 960)
		c.Check(err == nil, "frame C error: %v", err)
		gotC := mustParseRED(t, mustMarshalRED(t, pktC))
		c.Check(gotC.payloadType == 113, "outer PT = %d, want 113", gotC.payloadType)
		c.Check(len(gotC.redundant) == 0, "C must not carry pre-change redundancy, blocks = %d", len(gotC.redundant))
		c.Check(gotC.primaryPT == 110, "primary PT = %d, want 110", gotC.primaryPT)

		pktD, err := p.Packetize(frameD, 960)
		c.Check(err == nil, "frame D error: %v", err)
		gotD := mustParseRED(t, mustMarshalRED(t, pktD))
		c.Check(gotD.payloadType == 113, "outer PT = %d, want 113", gotD.payloadType)
		c.Check(len(gotD.redundant) == 1, "D blocks = %d, want 1", len(gotD.redundant))
		if len(gotD.redundant) == 1 {
			c.Check(gotD.redundant[0].payloadType == 110, "block PT = %d, want new Opus PT 110", gotD.redundant[0].payloadType)
			c.Check(bytes.Equal(gotD.redundant[0].data, frameC), "D block should hold C")
		}

		// Reset severs history as well.
		p.Reset()
		pktE, err := p.Packetize(frameE, 960)
		c.Check(err == nil, "frame E error: %v", err)
		c.Check(len(mustParseRED(t, mustMarshalRED(t, pktE)).redundant) == 0, "E must not carry pre-reset redundancy")

		pktF, err := p.Packetize(frameF, 960)
		c.Check(err == nil, "frame F error: %v", err)
		c.Check(len(mustParseRED(t, mustMarshalRED(t, pktF)).redundant) == 1, "F should carry E")

		// An invalid reconfiguration must fail without changing the generation.
		err = p.SetPayloadTypes(110, 110)
		c.Check(errors.Is(err, ErrOpusREDInvalidPayloadType), "invalid PT error = %v", err)
		pktG, err := p.Packetize(frameG, 960)
		c.Check(err == nil, "frame G error: %v", err)
		gotG := mustParseRED(t, mustMarshalRED(t, pktG))
		c.Check(gotG.payloadType == 113, "outer PT after failed reconfig = %d, want 113", gotG.payloadType)
		c.Check(len(gotG.redundant) == 2, "G blocks = %d, want E and F from the live generation", len(gotG.redundant))
		if len(gotG.redundant) == 2 {
			c.Check(bytes.Equal(gotG.redundant[0].data, frameE), "G oldest block should hold E")
			c.Check(bytes.Equal(gotG.redundant[1].data, frameF), "G newest block should hold F")
		}
	})
}
