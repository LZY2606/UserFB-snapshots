// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package rtp

import (
	"bytes"
	"errors"
	"testing"
	"time"

	"github.com/pion/rtp/task_review/taskcheck"
)

const (
	redTestOpusPayloadType = 111
	redTestREDPayloadType  = 63
)

// redTestBlock is a decoded RFC 2198 block, parsed independently from the
// production code so the wire vector can be checked byte by byte.
type redTestBlock struct {
	followBit   bool
	payloadType uint8
	offset      int
	length      int
	payload     []byte
}

// redTestDissect parses an RFC 2198 payload directly from the serialized bytes.
// Every block header carries a 1-bit follow flag, a 7-bit payload type, a
// 14-bit timestamp offset, and a 10-bit length. Redundant headers come first,
// then the primary header, then all block data in that same order.
func redTestDissect(payload []byte) ([]redTestBlock, redTestBlock, error) {
	var (
		redundant []redTestBlock
		primary   redTestBlock
		cursor    int
	)

	for {
		if cursor >= len(payload) {
			return nil, redTestBlock{}, errors.New("payload ended before the primary block header")
		}
		first := payload[cursor]
		if first&0x80 == 0 {
			primary.payloadType = first & 0x7F
			cursor++

			break
		}
		if cursor+4 > len(payload) {
			return nil, redTestBlock{}, errors.New("truncated redundant block header")
		}
		// Bytes after the payload type hold a 14-bit offset and a 10-bit
		// length: offset[13:6] | offset[5:0],length[9:8] | length[7:0].
		redundant = append(redundant, redTestBlock{
			followBit:   true,
			payloadType: first & 0x7F,
			offset:      int(payload[cursor+1])<<6 | int(payload[cursor+2]>>2),
			length:      int(payload[cursor+2]&0x03)<<8 | int(payload[cursor+3]),
		})
		cursor += 4
	}

	dataCursor := cursor
	for i := range redundant {
		if dataCursor+redundant[i].length > len(payload) {
			return nil, redTestBlock{}, errors.New("redundant block data exceeds payload")
		}
		redundant[i].payload = payload[dataCursor : dataCursor+redundant[i].length]
		dataCursor += redundant[i].length
	}
	primary.payload = payload[dataCursor:]

	return redundant, primary, nil
}

// redTestRoundTrip serializes pkt and returns the parsed wire packet. The
// returned payload is taken from the serialized bytes, not the Packet value.
func redTestRoundTrip(t *testing.T, pkt *Packet) Packet {
	t.Helper()
	raw, err := pkt.Marshal()
	if err != nil {
		t.Fatalf("marshal RED packet: %v", err)
	}
	var parsed Packet
	if err := parsed.Unmarshal(raw); err != nil {
		t.Fatalf("unmarshal RED packet: %v", err)
	}

	return parsed
}

func redTestNewPacketizer(t *testing.T, mtu uint16, sequencer Sequencer, timestamp uint32) *OpusREDPacketizer {
	t.Helper()
	packetizer, err := NewOpusREDPacketizer(mtu, redTestREDPayloadType, 0x1234, sequencer, timestamp)
	if err != nil {
		t.Fatalf("new Opus RED packetizer: %v", err)
	}

	return packetizer
}

func redTestPacketize(t *testing.T, packetizer *OpusREDPacketizer, payload []byte, samples uint32) Packet {
	t.Helper()
	packet, err := packetizer.Packetize(payload, samples, redTestOpusPayloadType)
	if err != nil {
		t.Fatalf("packetize RED frame: %v", err)
	}

	return redTestRoundTrip(t, packet)
}

func TestTaskOpusREDTwoFrameHistory(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		packetizer := redTestNewPacketizer(t, 1200, NewFixedSequencer(100), 1000)
		frameA := []byte{0xA1, 0xA2, 0xA3}
		frameB := []byte{0xB1, 0xB2}
		frameC := []byte{0xC1}
		frameD := []byte{0xD1, 0xD2, 0xD3, 0xD4}

		packetA := redTestPacketize(t, packetizer, frameA, 960)
		c.Check(packetA.PayloadType == redTestREDPayloadType, "outer RED PT: got %d", packetA.PayloadType)
		redundant, primary, err := redTestDissect(packetA.Payload)
		c.Check(err == nil, "dissect first packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 0, "first frame must not be redundant: got %d blocks", len(redundant))
			c.Check(primary.payloadType == redTestOpusPayloadType, "first primary PT: got %d", primary.payloadType)
			c.Check(bytes.Equal(primary.payload, frameA), "first primary payload: got %x", primary.payload)
		}

		packetB := redTestPacketize(t, packetizer, frameB, 960)
		redundant, primary, err = redTestDissect(packetB.Payload)
		c.Check(err == nil, "dissect second packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 1, "second frame should carry one redundant block: got %d", len(redundant))
			if len(redundant) == 1 {
				c.Check(redundant[0].followBit, "redundant header must set the follow bit")
				c.Check(redundant[0].payloadType == redTestOpusPayloadType, "redundant PT: got %d", redundant[0].payloadType)
				c.Check(redundant[0].offset == 960, "redundant offset: got %d", redundant[0].offset)
				c.Check(redundant[0].length == len(frameA), "redundant length: got %d", redundant[0].length)
				c.Check(bytes.Equal(redundant[0].payload, frameA), "redundant payload: got %x", redundant[0].payload)
			}
			c.Check(bytes.Equal(primary.payload, frameB), "second primary payload: got %x", primary.payload)
			c.Check(uint32(packetB.Timestamp)-960 == 1000, "recovered first timestamp: got %d", uint32(packetB.Timestamp)-960)
		}

		packetC := redTestPacketize(t, packetizer, frameC, 960)
		redundant, primary, err = redTestDissect(packetC.Payload)
		c.Check(err == nil, "dissect third packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 2, "third frame should carry two redundant blocks: got %d", len(redundant))
			if len(redundant) == 2 {
				c.Check(redundant[0].offset == 1920, "oldest offset: got %d", redundant[0].offset)
				c.Check(redundant[1].offset == 960, "newest offset: got %d", redundant[1].offset)
				c.Check(bytes.Equal(redundant[0].payload, frameA), "oldest payload: got %x", redundant[0].payload)
				c.Check(bytes.Equal(redundant[1].payload, frameB), "newest payload: got %x", redundant[1].payload)
				c.Check(len(redundant[0].payload) == len(frameA), "oldest length: got %d", len(redundant[0].payload))
				c.Check(len(redundant[1].payload) == len(frameB), "newest length: got %d", len(redundant[1].payload))
			}
			c.Check(bytes.Equal(primary.payload, frameC), "third primary payload: got %x", primary.payload)
			c.Check(packetC.SequenceNumber == 102, "third sequence: got %d", packetC.SequenceNumber)
		}

		packetD := redTestPacketize(t, packetizer, frameD, 960)
		redundant, primary, err = redTestDissect(packetD.Payload)
		c.Check(err == nil, "dissect fourth packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 2, "fourth frame should carry two redundant blocks: got %d", len(redundant))
			if len(redundant) == 2 {
				c.Check(bytes.Equal(redundant[0].payload, frameB), "evicted frame A, oldest payload: got %x", redundant[0].payload)
				c.Check(bytes.Equal(redundant[1].payload, frameC), "newest payload: got %x", redundant[1].payload)
			}
			c.Check(bytes.Equal(primary.payload, frameD), "fourth primary payload: got %x", primary.payload)
		}
	})
}

func TestTaskOpusREDWraparound(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Start one frame before both the 16-bit sequence wrap and the 32-bit
		// timestamp wrap.
		packetizer := redTestNewPacketizer(t, 1200, NewFixedSequencer(0xFFFE), 0xFFFFFF00)
		frameA := []byte{0xA1}
		frameB := []byte{0xB1}
		frameC := []byte{0xC1}
		frameD := []byte{0xD1}

		packetA := redTestPacketize(t, packetizer, frameA, 0x80)
		packetB := redTestPacketize(t, packetizer, frameB, 0x80)
		packetC := redTestPacketize(t, packetizer, frameC, 0x80)
		packetD := redTestPacketize(t, packetizer, frameD, 0x80)

		c.Check(packetA.SequenceNumber == 0xFFFE, "seq A: got %#x", packetA.SequenceNumber)
		c.Check(packetB.SequenceNumber == 0xFFFF, "seq B: got %#x", packetB.SequenceNumber)
		c.Check(packetC.SequenceNumber == 0x0000, "seq C must wrap: got %#x", packetC.SequenceNumber)
		c.Check(packetD.SequenceNumber == 0x0001, "seq D: got %#x", packetD.SequenceNumber)
		c.Check(packetC.Timestamp == 0, "timestamp C must wrap: got %#x", packetC.Timestamp)
		c.Check(packetD.Timestamp == 0x80, "timestamp D: got %#x", packetD.Timestamp)

		redundant, primary, err := redTestDissect(packetC.Payload)
		c.Check(err == nil, "dissect wrapped packet C: %v", err)
		if err == nil {
			c.Check(len(redundant) == 2, "packet C redundant blocks: got %d", len(redundant))
			if len(redundant) == 2 {
				c.Check(redundant[0].offset == 0x100, "oldest offset across wrap: got %#x", redundant[0].offset)
				c.Check(redundant[1].offset == 0x80, "newest offset across wrap: got %#x", redundant[1].offset)
				c.Check(bytes.Equal(redundant[0].payload, frameA), "oldest payload: got %x", redundant[0].payload)
				c.Check(bytes.Equal(redundant[1].payload, frameB), "newest payload: got %x", redundant[1].payload)
			}
			c.Check(bytes.Equal(primary.payload, frameC), "primary payload: got %x", primary.payload)
		}

		redundant, _, err = redTestDissect(packetD.Payload)
		c.Check(err == nil, "dissect wrapped packet D: %v", err)
		if err == nil {
			c.Check(len(redundant) == 2, "packet D redundant blocks: got %d", len(redundant))
			if len(redundant) == 2 {
				c.Check(redundant[0].offset == 0x100, "packet D oldest offset: got %#x", redundant[0].offset)
				c.Check(redundant[1].offset == 0x80, "packet D newest offset: got %#x", redundant[1].offset)
				c.Check(bytes.Equal(redundant[0].payload, frameB), "packet D oldest payload: got %x", redundant[0].payload)
				c.Check(bytes.Equal(redundant[1].payload, frameC), "packet D newest payload: got %x", redundant[1].payload)
				c.Check(packetD.Timestamp-uint32(redundant[0].offset) == 0xFFFFFF80, "recovered B timestamp: got %#x", packetD.Timestamp-uint32(redundant[0].offset))
				c.Check(packetD.Timestamp-uint32(redundant[1].offset) == 0, "recovered C timestamp: got %#x", packetD.Timestamp-uint32(redundant[1].offset))
			}
		}
	})
}

// redTestAbsSendTimeBytes independently computes the three-byte absolute send
// time extension payload for the given instant.
func redTestAbsSendTimeBytes(instant time.Time) [3]byte {
	nanos := uint64(instant.UnixNano())
	seconds := nanos/1e9 + 0x83AA7E80
	fraction := nanos % 1e9
	fraction <<= 32
	fraction /= 1e9
	value := (seconds<<32 | fraction) >> 14

	return [3]byte{byte(value >> 16), byte(value >> 8), byte(value)}
}

func TestTaskOpusREDHeaderExtensionBudget(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// With the extension enabled the outer header is 20 bytes, so a
		// 10-byte primary plus a 10-byte redundant block does not fit in 40
		// bytes. With only the 12-byte base header counted, it would fit and
		// the MTU check would be wrong.
		packetizer := redTestNewPacketizer(t, 40, NewFixedSequencer(500), 7000)
		instant := time.Unix(1700000000, 500000000)
		packetizer.timegen = func() time.Time { return instant }
		packetizer.EnableAbsSendTime(3)

		frameA := bytes.Repeat([]byte{0x11}, 10)
		frameB := bytes.Repeat([]byte{0x22}, 10)
		_ = redTestPacketize(t, packetizer, frameA, 960)
		packetB := redTestPacketize(t, packetizer, frameB, 960)

		raw, err := (&Packet{Header: packetB.Header, Payload: packetB.Payload}).Marshal()
		c.Check(err == nil, "marshal extended packet: %v", err)
		c.Check(len(raw) <= 40, "serialized packet must respect MTU: got %d bytes", len(raw))
		c.Check(packetB.Extension, "outer header must carry the extension")
		c.Check(packetB.ExtensionProfile == ExtensionProfileOneByte, "extension profile: got %#x", packetB.ExtensionProfile)
		expectedExtension := redTestAbsSendTimeBytes(instant)
		c.Check(bytes.Equal(packetB.GetExtension(3), expectedExtension[:]), "abs-send-time bytes: got %x want %x", packetB.GetExtension(3), expectedExtension)

		redundant, primary, dissectErr := redTestDissect(packetB.Payload)
		c.Check(dissectErr == nil, "dissect extended packet: %v", dissectErr)
		if dissectErr == nil {
			c.Check(len(redundant) == 0, "redundancy must be dropped by the extension budget: got %d blocks", len(redundant))
			c.Check(primary.payloadType == redTestOpusPayloadType, "primary PT: got %d", primary.payloadType)
			c.Check(bytes.Equal(primary.payload, frameB), "primary payload: got %x", primary.payload)
			c.Check(packetB.PayloadType == redTestREDPayloadType, "outer PT must still be RED: got %d", packetB.PayloadType)
		}
	})
}

func TestTaskOpusREDPrimaryRejected(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		packetizer := redTestNewPacketizer(t, 40, NewFixedSequencer(500), 9000)
		frameA := []byte{0x01, 0x02}
		frameB := []byte{0x03, 0x04}
		tooLarge := bytes.Repeat([]byte{0xFF}, 30)
		frameC := []byte{0x05}

		_ = redTestPacketize(t, packetizer, frameA, 960)
		_ = redTestPacketize(t, packetizer, frameB, 960)

		timestampBefore := packetizer.Timestamp
		_, err := packetizer.Packetize(tooLarge, 960, redTestOpusPayloadType)
		c.Check(errors.Is(err, ErrOpusREDPacketTooLarge), "oversized primary error: got %v", err)
		c.Check(packetizer.Timestamp == timestampBefore, "timestamp must not move on failure: got %d", packetizer.Timestamp)

		packetC := redTestPacketize(t, packetizer, frameC, 960)
		c.Check(packetC.SequenceNumber == 502, "sequence must not be consumed by a rejected primary: got %d", packetC.SequenceNumber)
		c.Check(packetC.Timestamp == 9000+2*960, "timestamp must skip the rejected frame: got %d", packetC.Timestamp)

		redundant, primary, dissectErr := redTestDissect(packetC.Payload)
		c.Check(dissectErr == nil, "dissect packet after rejection: %v", dissectErr)
		if dissectErr == nil {
			c.Check(len(redundant) == 2, "history must survive a rejected primary: got %d blocks", len(redundant))
			if len(redundant) == 2 {
				c.Check(bytes.Equal(redundant[0].payload, frameA), "oldest history payload: got %x", redundant[0].payload)
				c.Check(bytes.Equal(redundant[1].payload, frameB), "newest history payload: got %x", redundant[1].payload)
			}
			c.Check(bytes.Equal(primary.payload, frameC), "primary payload: got %x", primary.payload)
		}
	})
}

func TestTaskOpusREDOversizedHistory(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		packetizer := redTestNewPacketizer(t, 1200, NewFixedSequencer(10), 100)
		frameA := []byte{0xAA, 0xAB, 0xAC}
		oversized := bytes.Repeat([]byte{0xEE}, 1024) // Does not fit the 10-bit length.
		frameC := []byte{0xCC}

		_ = redTestPacketize(t, packetizer, frameA, 960)
		_ = redTestPacketize(t, packetizer, oversized, 960)
		packetC := redTestPacketize(t, packetizer, frameC, 960)

		redundant, primary, err := redTestDissect(packetC.Payload)
		c.Check(err == nil, "dissect oversized-history packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 1, "only the usable older frame should be redundant: got %d blocks", len(redundant))
			if len(redundant) == 1 {
				c.Check(bytes.Equal(redundant[0].payload, frameA), "usable older payload: got %x", redundant[0].payload)
				c.Check(redundant[0].offset == 1920, "usable older offset: got %d", redundant[0].offset)
			}
			c.Check(bytes.Equal(primary.payload, frameC), "primary payload: got %x", primary.payload)
		}

		// A 1023-byte frame is the largest payload the 10-bit length can carry.
		maxPacketizer := redTestNewPacketizer(t, 1300, NewFixedSequencer(20), 0)
		maxFrame := bytes.Repeat([]byte{0x7E}, 1023)
		_ = redTestPacketize(t, maxPacketizer, maxFrame, 960)
		maxPacket := redTestPacketize(t, maxPacketizer, []byte{0x42}, 960)
		redundant, _, err = redTestDissect(maxPacket.Payload)
		c.Check(err == nil, "dissect max-length packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 1, "max-length frame should be redundant: got %d blocks", len(redundant))
			if len(redundant) == 1 {
				c.Check(redundant[0].length == 1023, "max-length field: got %d", redundant[0].length)
				c.Check(bytes.Equal(redundant[0].payload, maxFrame), "max-length bytes mismatch")
			}
		}
	})
}

func TestTaskOpusREDInputBufferReuse(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		packetizer := redTestNewPacketizer(t, 1200, NewFixedSequencer(300), 0)
		frameA := []byte{0xDE, 0xAD, 0xBE, 0xEF}
		packetA := redTestPacketize(t, packetizer, frameA, 960)
		storedPayload := append([]byte(nil), packetA.Payload...)

		// Reuse the caller buffer for a different frame.
		copy(frameA, []byte{0x00, 0x00, 0x00, 0x00})
		packetB := redTestPacketize(t, packetizer, []byte{0x77}, 960)

		redundant, _, err := redTestDissect(packetB.Payload)
		c.Check(err == nil, "dissect reused-buffer packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 1, "reused-buffer packet redundant blocks: got %d", len(redundant))
			if len(redundant) == 1 {
				c.Check(bytes.Equal(redundant[0].payload, []byte{0xDE, 0xAD, 0xBE, 0xEF}), "history must copy the frame: got %x", redundant[0].payload)
			}
		}
		c.Check(bytes.Equal(packetA.Payload, storedPayload), "earlier packet payload must not be mutated")

		// The input buffer itself must not be retained: mutating it straight
		// after Packetize must not change the emitted primary block.
		incoming := []byte{0x10, 0x20, 0x30}
		packetC := redTestPacketize(t, packetizer, incoming, 960)
		emitted := append([]byte(nil), packetC.Payload...)
		copy(incoming, []byte{0x99, 0x98, 0x97})
		c.Check(bytes.Equal(packetC.Payload, emitted), "emitted payload must be independent of the input buffer")
		_, primary, err := redTestDissect(emitted)
		c.Check(err == nil, "dissect copied packet: %v", err)
		if err == nil {
			c.Check(bytes.Equal(primary.payload, []byte{0x10, 0x20, 0x30}), "primary must keep the original bytes: got %x", primary.payload)
		}
	})
}

func TestTaskOpusREDEmptyAndSilence(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		packetizer := redTestNewPacketizer(t, 1200, NewFixedSequencer(40), 5000)

		_, err := packetizer.Packetize(nil, 960, redTestOpusPayloadType)
		c.Check(errors.Is(err, ErrOpusREDEmptyPayload), "nil payload error: got %v", err)
		_, err = packetizer.Packetize([]byte{}, 960, redTestOpusPayloadType)
		c.Check(errors.Is(err, ErrOpusREDEmptyPayload), "empty payload error: got %v", err)
		c.Check(packetizer.Timestamp == 5000, "rejected empty payload must not move the clock: got %d", packetizer.Timestamp)

		_, err = packetizer.Packetize([]byte{0x01}, 0, redTestOpusPayloadType)
		c.Check(errors.Is(err, ErrOpusREDInvalidDuration), "zero duration error: got %v", err)

		packetA := redTestPacketize(t, packetizer, []byte{0x0A}, 960)
		c.Check(packetA.SequenceNumber == 40, "first sequence: got %d", packetA.SequenceNumber)
		packetizer.SkipSamples(960)
		packetB := redTestPacketize(t, packetizer, []byte{0x0B}, 960)
		c.Check(packetB.Timestamp == 5000+2*960, "SkipSamples must advance the clock: got %d", packetB.Timestamp)
		redundant, _, dissectErr := redTestDissect(packetB.Payload)
		c.Check(dissectErr == nil, "dissect silence packet: %v", dissectErr)
		if dissectErr == nil {
			c.Check(len(redundant) == 1, "redundant blocks after SkipSamples: got %d", len(redundant))
			if len(redundant) == 1 {
				c.Check(redundant[0].offset == 1920, "offset across silence: got %d", redundant[0].offset)
				c.Check(bytes.Equal(redundant[0].payload, []byte{0x0A}), "silence history payload: got %x", redundant[0].payload)
			}
		}
	})
}

func TestTaskOpusREDExpiry(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// 0x3FFF is the largest timestamp offset; 0x4000 expires the frame.
		packetizer := redTestNewPacketizer(t, 1200, NewFixedSequencer(70), 0)
		_ = redTestPacketize(t, packetizer, []byte{0xAA}, 1)
		packetizer.SkipSamples(0x3FFE)
		packetB := redTestPacketize(t, packetizer, []byte{0xBB}, 1)
		redundant, _, err := redTestDissect(packetB.Payload)
		c.Check(err == nil, "dissect max-offset packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 1, "0x3FFF offset must still be carried: got %d blocks", len(redundant))
			if len(redundant) == 1 {
				c.Check(redundant[0].offset == 0x3FFF, "max offset: got %#x", redundant[0].offset)
			}
		}

		packetizer.SkipSamples(1)
		packetC := redTestPacketize(t, packetizer, []byte{0xCC}, 1)
		redundant, _, err = redTestDissect(packetC.Payload)
		c.Check(err == nil, "dissect expired packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 1, "only the recent frame should remain: got %d blocks", len(redundant))
			if len(redundant) == 1 {
				c.Check(redundant[0].offset == 2, "recent offset: got %d", redundant[0].offset)
				c.Check(bytes.Equal(redundant[0].payload, []byte{0xBB}), "recent payload: got %x", redundant[0].payload)
			}
		}

		// Jump across a full 32-bit timestamp cycle. A uint32 subtraction would
		// wrap the elapsed time back into range and resurrect the old frames.
		fullCycle := redTestNewPacketizer(t, 1200, NewFixedSequencer(90), 0)
		_ = redTestPacketize(t, fullCycle, []byte{0x11}, 1)
		fullCycle.SkipSamples(0x3FFF)
		_ = redTestPacketize(t, fullCycle, []byte{0x22}, 1)
		fullCycle.SkipSamples(0xFFFFC100)
		packetWrapped := redTestPacketize(t, fullCycle, []byte{0x33}, 1)
		redundant, _, err = redTestDissect(packetWrapped.Payload)
		c.Check(err == nil, "dissect full-cycle packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 0, "frames expired across a full 32-bit cycle must not resurrect: got %d blocks", len(redundant))
			// Confirm the wrapped 32-bit distance would have looked valid.
			c.Check(uint32(packetWrapped.Timestamp)-uint32(0) <= 0x3FFF, "test vector must exercise the wraparound trap")
		}
	})
}

func TestTaskOpusREDGenerationChange(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		packetizer := redTestNewPacketizer(t, 1200, NewFixedSequencer(200), 1000)
		otherOpusType := uint8(redTestOpusPayloadType + 1)
		otherREDType := uint8(redTestREDPayloadType + 1)
		const (
			payloadA = 0xA0
			payloadB = 0xB0
			payloadC = 0xC0
			payloadD = 0xD0
			payloadE = 0xE0
			payloadF = 0xF0
			payloadG = 0x07
			payloadH = 0x08
			payloadI = 0x09
			payloadJ = 0x0A
		)

		_ = redTestPacketize(t, packetizer, []byte{payloadA}, 960)
		packetB := redTestPacketize(t, packetizer, []byte{payloadB}, 960)
		redundant, _, err := redTestDissect(packetB.Payload)
		c.Check(err == nil && len(redundant) == 1, "baseline redundancy: blocks=%d err=%v", len(redundant), err)

		// Opus payload type change starts a new generation.
		packetC, err := packetizer.Packetize([]byte{payloadC}, 960, otherOpusType)
		c.Check(err == nil, "packetize new Opus PT: %v", err)
		if err == nil {
			parsedC := redTestRoundTrip(t, packetC)
			redundant, primary, dissectErr := redTestDissect(parsedC.Payload)
			c.Check(dissectErr == nil, "dissect new-generation packet: %v", dissectErr)
			if dissectErr == nil {
				c.Check(len(redundant) == 0, "new Opus PT must not inherit old redundancy: got %d blocks", len(redundant))
				c.Check(primary.payloadType == otherOpusType, "primary PT after generation change: got %d", primary.payloadType)
				c.Check(parsedC.PayloadType == redTestREDPayloadType, "outer PT after Opus change: got %d", parsedC.PayloadType)
			}
		}
		packetD := func() Packet {
			pkt, pktErr := packetizer.Packetize([]byte{payloadD}, 960, otherOpusType)
			if pktErr != nil {
				t.Fatalf("packetize D: %v", pktErr)
			}

			return redTestRoundTrip(t, pkt)
		}()
		redundant, _, err = redTestDissect(packetD.Payload)
		c.Check(err == nil, "dissect same-generation packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 1, "same generation should carry redundancy: got %d blocks", len(redundant))
			if len(redundant) == 1 {
				c.Check(bytes.Equal(redundant[0].payload, []byte{payloadC}), "new-generation history payload: got %x", redundant[0].payload)
			}
		}

		// RED payload type change starts a new generation.
		c.Check(packetizer.SetREDPayloadType(otherREDType) == nil, "set RED PT should succeed")
		packetE := func() Packet {
			pkt, pktErr := packetizer.Packetize([]byte{payloadE}, 960, otherOpusType)
			if pktErr != nil {
				t.Fatalf("packetize E: %v", pktErr)
			}

			return redTestRoundTrip(t, pkt)
		}()
		redundant, primary, err := redTestDissect(packetE.Payload)
		c.Check(err == nil, "dissect RED-generation packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 0, "new RED PT must not inherit old redundancy: got %d blocks", len(redundant))
			c.Check(packetE.PayloadType == otherREDType, "outer PT after RED change: got %d", packetE.PayloadType)
			c.Check(primary.payloadType == otherOpusType, "primary PT after RED change: got %d", primary.payloadType)
		}
		packetF := func() Packet {
			pkt, pktErr := packetizer.Packetize([]byte{payloadF}, 960, otherOpusType)
			if pktErr != nil {
				t.Fatalf("packetize F: %v", pktErr)
			}

			return redTestRoundTrip(t, pkt)
		}()
		redundant, _, err = redTestDissect(packetF.Payload)
		c.Check(err == nil, "dissect post-RED-change packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 1, "post-RED-change history: got %d blocks", len(redundant))
			if len(redundant) == 1 {
				c.Check(bytes.Equal(redundant[0].payload, []byte{payloadE}), "post-RED-change payload: got %x", redundant[0].payload)
			}
		}

		// Directly swapping the RED payload type without the setter is also a
		// generation change.
		packetizer.REDPayloadType = otherREDType + 1
		packetG, err := packetizer.Packetize([]byte{payloadG}, 960, otherOpusType)
		c.Check(err == nil, "packetize direct RED PT change: %v", err)
		if err == nil {
			parsedG := redTestRoundTrip(t, packetG)
			redundant, _, dissectErr := redTestDissect(parsedG.Payload)
			c.Check(dissectErr == nil, "dissect direct-change packet: %v", dissectErr)
			if dissectErr == nil {
				c.Check(len(redundant) == 0, "direct RED PT change must not inherit redundancy: got %d blocks", len(redundant))
				c.Check(parsedG.PayloadType == otherREDType+1, "outer PT after direct change: got %d", parsedG.PayloadType)
			}
		}

		// Reset also starts a new generation.
		packetizer.Reset()
		packetH, err := packetizer.Packetize([]byte{payloadH}, 960, otherOpusType)
		c.Check(err == nil, "packetize after reset: %v", err)
		if err == nil {
			parsedH := redTestRoundTrip(t, packetH)
			redundant, _, dissectErr := redTestDissect(parsedH.Payload)
			c.Check(dissectErr == nil, "dissect reset packet: %v", dissectErr)
			if dissectErr == nil {
				c.Check(len(redundant) == 0, "reset must drop the old generation: got %d blocks", len(redundant))
			}
		}
		packetI, err := packetizer.Packetize([]byte{payloadI}, 960, otherOpusType)
		c.Check(err == nil, "packetize after reset history: %v", err)
		if err == nil {
			parsedI := redTestRoundTrip(t, packetI)
			redundant, _, dissectErr := redTestDissect(parsedI.Payload)
			c.Check(dissectErr == nil, "dissect post-reset packet: %v", dissectErr)
			if dissectErr == nil {
				c.Check(len(redundant) == 1, "post-reset generation history: got %d blocks", len(redundant))
				if len(redundant) == 1 {
					c.Check(bytes.Equal(redundant[0].payload, []byte{payloadH}), "post-reset payload: got %x", redundant[0].payload)
				}
			}
		}

		// Payload type validation.
		c.Check(errors.Is(packetizer.SetREDPayloadType(0x80), ErrOpusREDPayloadTypeOutOfRange), "RED PT above seven bits must be rejected")
		c.Check(errors.Is(packetizer.SetREDPayloadType(otherOpusType), ErrOpusREDPayloadTypeCollision), "RED PT equal to the current Opus PT must be rejected")
		_, err = packetizer.Packetize([]byte{payloadJ}, 960, packetizer.REDPayloadType)
		c.Check(errors.Is(err, ErrOpusREDPayloadTypeCollision), "equal Opus and RED PTs must be rejected: got %v", err)
		_, err = packetizer.Packetize([]byte{payloadJ}, 960, 0x80)
		c.Check(errors.Is(err, ErrOpusREDPayloadTypeOutOfRange), "Opus PT above seven bits must be rejected: got %v", err)
		_, err = NewOpusREDPacketizer(1200, 0x80, 1, NewFixedSequencer(1), 0)
		c.Check(errors.Is(err, ErrOpusREDPayloadTypeOutOfRange), "constructor must reject an out-of-range RED PT: got %v", err)
		_, err = NewOpusREDPacketizer(opusREDMinMTU-1, redTestREDPayloadType, 1, NewFixedSequencer(1), 0)
		c.Check(errors.Is(err, ErrOpusREDInvalidMTU), "constructor must reject a too-small MTU: got %v", err)
	})
}

func TestTaskOpusREDPrimaryOnly(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// The primary fits but no redundant block does.
		packetizer := redTestNewPacketizer(t, 20, NewFixedSequencer(1), 100)
		frameA := []byte{0x01, 0x02, 0x03, 0x04, 0x05}
		frameB := []byte{0x06, 0x07, 0x08, 0x09, 0x0A}
		packetA := redTestPacketize(t, packetizer, frameA, 960)
		packetB := redTestPacketize(t, packetizer, frameB, 960)

		redundant, primary, err := redTestDissect(packetB.Payload)
		c.Check(err == nil, "dissect primary-only packet: %v", err)
		if err == nil {
			c.Check(len(redundant) == 0, "primary-only RED must have no redundant blocks: got %d", len(redundant))
			c.Check(primary.payloadType == redTestOpusPayloadType, "primary-only primary PT: got %d", primary.payloadType)
			c.Check(bytes.Equal(primary.payload, frameB), "primary-only payload: got %x", primary.payload)
		}
		c.Check(packetB.PayloadType == redTestREDPayloadType, "primary-only packet outer PT must be RED: got %d", packetB.PayloadType)
		rawA, marshalErr := (&Packet{Header: packetA.Header, Payload: packetA.Payload}).Marshal()
		c.Check(marshalErr == nil, "marshal primary-only packet: %v", marshalErr)
		c.Check(len(rawA) == 12+1+len(frameA), "primary-only size: got %d", len(rawA))
	})
}
