package vorbis

import (
	"testing"

	"github.com/jfreymuth/vorbis/task_review/taskcheck"
)

func newTestDecoder(t *testing.T, data *GobVorbis) *Decoder {
	t.Helper()
	var dec Decoder
	for _, header := range data.Headers {
		if err := dec.ReadHeader(header); err != nil {
			t.Fatal(err)
		}
	}
	return &dec
}

func packetIsLong(dec *Decoder, packet []byte) (long, prev, next bool) {
	r := newBitReader(packet)
	r.ReadBool()
	mode := dec.modes[r.Read8(ilog(len(dec.modes)-1))]
	long = mode.blockflag == 1
	if long {
		prev = r.ReadBool()
		next = r.ReadBool()
	}
	return
}

// TestTaskPacketSpanFrames commits every packet of the real compressed
// stream through PacketSpan and compares the half-open interval sizes with
// the frame counts Decode delivers packet by packet. Both short->long and
// long->short transitions are exercised.
func TestTaskPacketSpanFrames(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		data, err := readTestFile()
		if err != nil {
			t.Fatal(err)
		}
		dec := newTestDecoder(t, data)
		ref := newTestDecoder(t, data)

		c.Check(dec.blocksize[0] == 256 && dec.blocksize[1] == 2048,
			"unexpected block sizes: %v", dec.blocksize)
		c.Check(dec.Channels() == 1, "expected one channel, got %d", dec.Channels())

		span, err := dec.NewPacketSpan(0)
		c.Check(err == nil, "NewPacketSpan failed: %v", err)

		var previousEnd int64
		var previousBlock int
		sawShortToLong, sawLongToShort := false, false
		prevLong := false
		for i, packet := range data.Packets {
			s, err := span.Append(packet, dec.BufferSize())
			c.Check(err == nil, "Append packet %d failed: %v", i, err)

			out, err := ref.Decode(packet)
			c.Check(err == nil, "reference Decode packet %d failed: %v", i, err)
			frames := int64(len(out) / ref.Channels())

			c.Check(s.Start == previousEnd,
				"packet %d: interval start %d does not continue previous end %d", i, s.Start, previousEnd)
			c.Check(s.End-s.Start == frames,
				"packet %d: span gives %d frames, Decode gives %d", i, s.End-s.Start, frames)
			c.Check(s.PreviousBlockSize == previousBlock,
				"packet %d: previous block size %d, want %d", i, s.PreviousBlockSize, previousBlock)

			long, wPrev, _ := packetIsLong(dec, packet)
			wantBlock := dec.blocksize[0]
			if long {
				wantBlock = dec.blocksize[1]
			}
			c.Check(s.BlockSize == wantBlock,
				"packet %d: block size %d, want %d", i, s.BlockSize, wantBlock)

			if i == 0 {
				c.Check(s.Start == 0 && s.End == 0,
					"first packet must produce no frames, got [%d,%d)", s.Start, s.End)
			} else if long && !prevLong {
				sawShortToLong = true
				// long block with a short previous window: 1024 - 448
				c.Check(!wPrev && s.End-s.Start == 576,
					"short->long packet %d delivered %d frames", i, s.End-s.Start)
			} else if !long && prevLong {
				sawLongToShort = true
				// short block after a long block: 128 + 448
				c.Check(s.End-s.Start == 576,
					"long->short packet %d delivered %d frames", i, s.End-s.Start)
			} else if long {
				c.Check(s.End-s.Start == 1024,
					"long->long packet %d delivered %d frames", i, s.End-s.Start)
			} else {
				c.Check(s.End-s.Start == 128,
					"short->short packet %d delivered %d frames", i, s.End-s.Start)
			}

			previousEnd = s.End
			previousBlock = wantBlock
			prevLong = long
		}
		c.Check(sawShortToLong, "stream never transitions from short to long blocks")
		c.Check(sawLongToShort, "stream never transitions from long to short blocks")
		c.Check(span.Frame() == previousEnd,
			"frame position %d does not match last interval end %d", span.Frame(), previousEnd)
	})
}

// TestTaskPacketSpanReject exercises every rejection branch. A rejected
// packet must never commit, so the same stream continues correctly when a
// valid packet is retried afterwards.
func TestTaskPacketSpanReject(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		data, err := readTestFile()
		if err != nil {
			t.Fatal(err)
		}
		dec := newTestDecoder(t, data)

		// NewPacketSpan requires a completed setup.
		var bare Decoder
		_, err = bare.NewPacketSpan(0)
		c.Check(err == errSpanHeaders, "expected errSpanHeaders, got %v", err)

		span, err := dec.NewPacketSpan(7000)
		c.Check(err == nil, "NewPacketSpan failed: %v", err)

		// First packet only establishes the overlap and yields no frames.
		first, err := span.Append(data.Packets[0], 0)
		c.Check(err == nil && first.Start == 7000 && first.End == 7000,
			"first packet span = %+v, err %v", first, err)

		// Not an audio packet: flip the packet type bit.
		notAudio := append([]byte(nil), data.Packets[1]...)
		notAudio[0] |= 1
		before := span.Frame()
		_, err = span.Append(notAudio, dec.BufferSize())
		c.Check(err == errSpanNotAudio, "expected errSpanNotAudio, got %v", err)
		c.Check(span.Frame() == before, "rejected packet advanced the frame position")

		// Invalid mode number: a span with three modes reads two mode bits,
		// so a value of three is out of range.
		threeModes := &PacketSpan{
			blocksize: dec.blocksize,
			modes:     []mode{{blockflag: 0}, {blockflag: 1}, {blockflag: 0}},
			offset:    dec.blocksize[1]/4 - dec.blocksize[0]/4,
			frame:     0,
		}
		// audio bit 0, mode bits 1:1 = 3.
		_, err = threeModes.Append([]byte{0x06}, dec.BufferSize())
		c.Check(err == errSpanMode, "expected errSpanMode, got %v", err)
		s, err := threeModes.Append([]byte{0x00}, dec.BufferSize())
		c.Check(err == nil, "valid packet after invalid mode failed: %v", err)
		c.Check(s.Start == 0 && s.End == 0, "first packet on fresh span must be empty, got %+v", s)

		// Missing required header bits: an empty packet runs out on the
		// very first read, and a long-block packet of a span with a wide
		// mode table (6 modes + 2 window flags = 9 bits) runs out inside
		// its second byte.
		_, err = span.Append(nil, dec.BufferSize())
		c.Check(err == errSpanHeaderBits, "empty packet: expected errSpanHeaderBits, got %v", err)
		wideModes := make([]mode, 64)
		wideModes[1] = mode{blockflag: 1}
		wideSpan := &PacketSpan{
			blocksize: dec.blocksize,
			modes:     wideModes,
			offset:    dec.blocksize[1]/4 - dec.blocksize[0]/4,
		}
		// audio=0, mode=1 (long); the two window flags have no second byte.
		_, err = wideSpan.Append([]byte{0x02}, dec.BufferSize())
		c.Check(err == errSpanHeaderBits, "truncated long packet: expected errSpanHeaderBits, got %v", err)
		c.Check(span.Frame() == before, "header-bit failures advanced the frame position")

		// Capacity shortfall. The second real packet delivers 128 frames.
		small, err := span.Append(data.Packets[1], 127)
		c.Check(err == errSpanCapacity, "expected errSpanCapacity, got %v", err)
		c.Check(small == (Span{}), "rejected call must return the zero Span, got %+v", small)
		ok, err := span.Append(data.Packets[1], dec.BufferSize())
		c.Check(err == nil, "retry after capacity failure failed: %v", err)
		c.Check(ok.End-ok.Start == 128, "retried packet delivered %d frames", ok.End-ok.Start)

		// Contradictory neighbor flags. The real packets 3 and 4 are long
		// blocks; packet 3 declares next=true, so a packet 4 with prev=false
		// is inconsistent.
		for i := 2; i <= 3; i++ {
			_, err = span.Append(data.Packets[i], dec.BufferSize())
			c.Check(err == nil, "setup packet %d failed: %v", i, err)
		}
		contradictory := append([]byte(nil), data.Packets[4]...)
		// bits are audio, mode, prev, next; clear the prev flag bit.
		contradictory[0] &^= 1 << 2
		_, err = span.Append(contradictory, dec.BufferSize())
		c.Check(err == errSpanWindow, "expected errSpanWindow, got %v", err)

		// The failure must not pollute the stream: retry the untouched real
		// packet 4 and then keep going, comparing every frame count with a
		// fresh reference decode.
		ref := newTestDecoder(t, data)
		for i := 0; i < 4; i++ {
			if _, err := ref.Decode(data.Packets[i]); err != nil {
				t.Fatal(err)
			}
		}
		for i := 4; i < len(data.Packets); i++ {
			s, err := span.Append(data.Packets[i], dec.BufferSize())
			c.Check(err == nil, "packet %d after window conflict failed: %v", i, err)
			out, err := ref.Decode(data.Packets[i])
			c.Check(err == nil, "reference decode packet %d failed: %v", i, err)
			c.Check(s.End-s.Start == int64(len(out)/ref.Channels()),
				"packet %d after conflict: %d span frames vs %d decoded frames",
				i, s.End-s.Start, len(out)/ref.Channels())
		}

		// A sequence carrying a contradictory next flag: packet 3 is a long
		// block whose real next flag promises another long boundary, but the
		// tampered copy declares a short one. It commits (the contradiction
		// only becomes visible with the next packet), then the real packet 4
		// with prev=true has to be rejected.
		conflict, err := dec.NewPacketSpan(0)
		c.Check(err == nil, "second NewPacketSpan failed: %v", err)
		for i := 0; i < 3; i++ {
			if _, err := conflict.Append(data.Packets[i], dec.BufferSize()); err != nil {
				t.Fatalf("setup packet %d failed: %v", i, err)
			}
		}
		tamperedNext := append([]byte(nil), data.Packets[3]...)
		tamperedNext[0] &^= 1 << 3 // clear the long block's next flag
		_, err = conflict.Append(tamperedNext, dec.BufferSize())
		c.Check(err == nil, "tampered next declaration should commit: %v", err)
		_, err = conflict.Append(data.Packets[4], dec.BufferSize())
		c.Check(err == errSpanWindow, "contradictory next flag: expected errSpanWindow, got %v", err)

		// Recovery: reset and replay the whole legal, continuous stream,
		// with every frame count matched against a fresh reference decode.
		conflict.Reset(0)
		cleanRef := newTestDecoder(t, data)
		for i, packet := range data.Packets {
			s, err := conflict.Append(packet, dec.BufferSize())
			c.Check(err == nil, "replay packet %d after reset failed: %v", i, err)
			out, err := cleanRef.Decode(packet)
			c.Check(err == nil, "reference replay packet %d failed: %v", i, err)
			c.Check(s.End-s.Start == int64(len(out)/cleanRef.Channels()),
				"replay packet %d: %d span frames vs %d decoded frames",
				i, s.End-s.Start, len(out)/cleanRef.Channels())
		}
	})
}

// TestTaskPacketSpanQuery checks that the non-committing entry point never
// advances the span or the decoder's PCM overlap state and never touches
// spectrum buffers.
func TestTaskPacketSpanQuery(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		data, err := readTestFile()
		if err != nil {
			t.Fatal(err)
		}
		dec := newTestDecoder(t, data)
		span, err := dec.NewPacketSpan(0)
		c.Check(err == nil, "NewPacketSpan failed: %v", err)

		// Repeated queries on the same packet return identical results and
		// leave the span at its initial frame.
		q1, err := span.Query(data.Packets[0])
		c.Check(err == nil, "Query failed: %v", err)
		for i := 0; i < 5; i++ {
			q, qerr := span.Query(data.Packets[0])
			c.Check(qerr == nil && q == q1, "query %d changed result: %+v vs %+v", i, q, q1)
		}
		c.Check(span.Frame() == 0, "Query advanced frame position to %d", span.Frame())

		// Nothing has been decoded: overlap and spectrum buffers stay zero
		// and the decoder has no overlap state.
		c.Check(!dec.hasOverlap, "Query set the decoder's overlap flag")
		overlapSum := float32(0)
		for _, v := range dec.overlap {
			overlapSum += v
		}
		c.Check(overlapSum == 0, "Query wrote %g into the decoder overlap", overlapSum)
		rawSum := float32(0)
		for _, ch := range dec.rawBuffer {
			for _, v := range ch {
				rawSum += v
			}
		}
		c.Check(rawSum == 0, "Query ran spectrum processing (raw buffer sum %g)", rawSum)

		// A query of an invalid packet reports the error but does not commit.
		_, err = span.Query(nil)
		c.Check(err == errSpanHeaderBits, "expected errSpanHeaderBits, got %v", err)
		c.Check(span.Frame() == 0, "failed query advanced frame position")

		// After the queries, committing still starts at frame zero, and a
		// full decode matches a decoder that was never queried through.
		first, err := span.Append(data.Packets[0], dec.BufferSize())
		c.Check(err == nil && first.Start == 0 && first.End == 0,
			"append after queries gave %+v, %v", first, err)

		ref := newTestDecoder(t, data)
		if _, err := ref.Decode(data.Packets[0]); err != nil {
			t.Fatal(err)
		}
		for i := 1; i < len(data.Packets); i++ {
			q, qerr := span.Query(data.Packets[i])
			c.Check(qerr == nil, "query packet %d failed: %v", i, qerr)
			s, aerr := span.Append(data.Packets[i], dec.BufferSize())
			c.Check(aerr == nil, "append packet %d failed: %v", i, aerr)
			c.Check(q == s, "packet %d: query %+v != append %+v", i, q, s)
			out, derr := ref.Decode(data.Packets[i])
			c.Check(derr == nil, "reference decode packet %d failed: %v", i, derr)
			c.Check(s.End-s.Start == int64(len(out)/ref.Channels()),
				"packet %d frame count mismatch", i)
		}
	})
}

// TestTaskPacketSpanReset checks that Reset installs a new absolute start
// frame while keeping the setup, and that previously returned spans stay
// usable as plain values.
func TestTaskPacketSpanReset(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		data, err := readTestFile()
		if err != nil {
			t.Fatal(err)
		}
		dec := newTestDecoder(t, data)
		span, err := dec.NewPacketSpan(0)
		c.Check(err == nil, "NewPacketSpan failed: %v", err)

		saved := make([]Span, 0, 4)
		for i := 0; i < 4; i++ {
			s, err := span.Append(data.Packets[i], dec.BufferSize())
			c.Check(err == nil, "append packet %d failed: %v", i, err)
			saved = append(saved, s)
		}
		oldEnd := span.Frame()
		c.Check(oldEnd > 0, "expected committed frames before reset")

		const newStart int64 = 123456
		span.Reset(newStart)
		c.Check(span.Frame() == newStart, "reset frame = %d, want %d", span.Frame(), newStart)

		// Setup is unchanged: the same packets still parse.
		first, err := span.Append(data.Packets[0], dec.BufferSize())
		c.Check(err == nil, "first packet after reset failed: %v", err)
		c.Check(first.Start == newStart && first.End == newStart &&
			first.BlockSize == dec.blocksize[0] && first.PreviousBlockSize == 0,
			"first span after reset = %+v", first)

		second, err := span.Append(data.Packets[1], dec.BufferSize())
		c.Check(err == nil, "second packet after reset failed: %v", err)
		c.Check(second.Start == newStart && second.End == newStart+128,
			"second span after reset = %+v", second)
		c.Check(second.PreviousBlockSize == dec.blocksize[0],
			"previous block size after reset = %d", second.PreviousBlockSize)

		// Spans handed out before the reset are plain values and survive it.
		c.Check(saved[0].End == 0 && saved[3].End == oldEnd,
			"old spans changed after reset: %+v %+v", saved[0], saved[3])
	})
}
