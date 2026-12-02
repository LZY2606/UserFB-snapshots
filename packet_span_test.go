package vorbis

import (
	"errors"
	"testing"

	"github.com/jfreymuth/vorbis/task_review/taskcheck"
)

// packet_span_test.go is the regression for the lightweight packet-header
// duration checker (span.go). Every top-level TestTask records its
// assertions through taskcheck.C.Check inside taskcheck.Run.

// loadSpanTestData loads the complete packet sequence shipped with the
// package (testdata/test.gob), the same material TestDecode uses.
func loadSpanTestData(t *testing.T) *GobVorbis {
	t.Helper()
	data, err := readTestFile()
	if err != nil {
		t.Fatalf("read testdata/test.gob: %v", err)
	}
	return data
}

// setupSpanDecoder reads the three Vorbis headers into a fresh Decoder.
func setupSpanDecoder(t *testing.T, data *GobVorbis) *Decoder {
	t.Helper()
	var d Decoder
	for _, header := range data.Headers {
		if err := d.ReadHeader(header); err != nil {
			t.Fatalf("ReadHeader: %v", err)
		}
	}
	if !d.HeadersRead() {
		t.Fatal("decoder headers were not read")
	}
	return &d
}

// packBits packs LSB-first bit values into bytes (bit i lands in byte i/8,
// bit i%8), matching the bitReader's least-significant-bit-first order.
func packBits(bits ...int) []byte {
	packet := make([]byte, (len(bits)+7)/8)
	for i, bit := range bits {
		if bit != 0 {
			packet[i/8] |= 1 << uint(i%8)
		}
	}
	return packet
}

// overlapNonZero counts the nonzero interleaved PCM overlap samples.
func overlapNonZero(d *Decoder) int {
	n := 0
	for _, v := range d.overlap {
		if v != 0 {
			n++
		}
	}
	return n
}

// TestTaskPacketSpanDecodeParity compares the checker's per-packet frame
// counts against the original Decode on the shipped complete packet
// sequence, and pins the half-open absolute intervals and current/previous
// block lengths, including the short->long and long->short transitions.
func TestTaskPacketSpanDecodeParity(t *testing.T) {
	taskcheck.Run(t, func(C *taskcheck.C) {
		data := loadSpanTestData(t)
		setup := setupSpanDecoder(t, data)
		ref := setupSpanDecoder(t, data)

		shortBlock := setup.blocksize[0]
		longBlock := setup.blocksize[1]
		C.Check(setup.Channels() == 1, "setup channels = %d, want 1", setup.Channels())
		C.Check(shortBlock == 256 && longBlock == 2048,
			"shipped setup block sizes = %d/%d, want 256/2048", shortBlock, longBlock)
		C.Check(len(setup.modes) == 2, "shipped mode table size = %d, want 2", len(setup.modes))

		checker, err := NewSpanChecker(setup, 0)
		C.Check(err == nil, "NewSpanChecker from normal setup: %v", err)

		spans := make([]Span, 0, len(data.Packets))
		totalDecodeFrames := 0
		sawShortToLong := false
		sawLongToShort := false
		var previous Span

		for i, packet := range data.Packets {
			// The original decode entry is the frame-count reference.
			out, decodeErr := ref.Decode(packet)
			C.Check(decodeErr == nil, "packet %d: Decode returned error: %v", i, decodeErr)
			decodeFrames := len(out) / ref.Channels()
			totalDecodeFrames += decodeFrames

			// Query is the non-committing twin of Submit on the same state.
			queried, queryErr := checker.Query(packet)
			C.Check(queryErr == nil, "packet %d: Query returned error: %v", i, queryErr)

			// The capacity is exactly the frames Decode produced, i.e. the
			// per-channel PCM frame upper bound a caller would allocate.
			span, submitErr := checker.Submit(packet, decodeFrames)
			C.Check(submitErr == nil, "packet %d: Submit(capacity=%d) returned error: %v",
				i, decodeFrames, submitErr)

			C.Check(span.Frames == decodeFrames,
				"packet %d: checker frames %d != Decode frames %d (len(out)=%d channels=%d)",
				i, span.Frames, decodeFrames, len(out), ref.Channels())
			C.Check(queried == span,
				"packet %d: Query span %+v != Submit span %+v", i, queried, span)
			C.Check(span.End-span.Start == int64(span.Frames),
				"packet %d: interval width %d does not match Frames %d",
				i, span.End-span.Start, span.Frames)

			wantBlock := shortBlock
			if span.LongBlock {
				wantBlock = longBlock
			}
			C.Check(span.BlockSize == wantBlock,
				"packet %d: current BlockSize=%d, want %d", i, span.BlockSize, wantBlock)
			if i > 0 {
				C.Check(span.Start == previous.End,
					"packet %d: interval not contiguous: Start=%d previous End=%d",
					i, span.Start, previous.End)
				if previous.BlockSize == shortBlock && span.BlockSize == longBlock {
					sawShortToLong = true
				}
				if previous.BlockSize == longBlock && span.BlockSize == shortBlock {
					sawLongToShort = true
				}
			}
			previous = span
			spans = append(spans, span)
		}

		C.Check(len(spans) == len(data.Packets),
			"produced %d spans for %d packets", len(spans), len(data.Packets))
		C.Check(sawShortToLong, "shipped sequence contains no short->long transition")
		C.Check(sawLongToShort, "shipped sequence contains no long->short transition")

		// The first packet only establishes overlap: empty interval at the
		// absolute start and zero delivered frames.
		C.Check(spans[0].First && spans[0].Frames == 0 &&
			spans[0].Start == 0 && spans[0].End == 0 && spans[0].PrevBlockSize == 0,
			"first packet span = %+v, want zero-frame overlap-establishing span", spans[0])

		// Anchors for the actual adjacent-length delivery math with
		// short=256, long=2048 and offset=2048/4-256/4=448. A naive
		// current-blocksize/2 rule would give 1024 at pkt3 and 128 at pkt6.
		C.Check(spans[3].Frames == 576 &&
			spans[3].BlockSize == 2048 && spans[3].PrevBlockSize == 256 &&
			spans[3].PrevWindow == false && spans[3].NextWindow == true,
			"short->long anchor packet 3: %+v, want 576/long/prev=256/prevFlag=false/nextFlag=true",
			spans[3])
		C.Check(spans[3].Start == 256 && spans[3].End == 832,
			"packet 3 interval = [%d,%d), want [256,832)", spans[3].Start, spans[3].End)
		C.Check(spans[6].Frames == 576 &&
			spans[6].BlockSize == 256 && spans[6].PrevBlockSize == 2048,
			"long->short anchor packet 6: %+v, want 576/short/prev=2048", spans[6])
		C.Check(spans[6].Start == 2880 && spans[6].End == 3456,
			"packet 6 interval = [%d,%d), want [2880,3456)", spans[6].Start, spans[6].End)

		last := spans[len(spans)-1]
		C.Check(last.End == int64(totalDecodeFrames),
			"final interval end %d != sum of Decode frames %d", last.End, totalDecodeFrames)
		C.Check(totalDecodeFrames == 44864,
			"shipped sequence total Decode frames = %d, anchored to 44864", totalDecodeFrames)
	})
}

// TestTaskPacketSpanRejectBranches exercises every Submit rejection rule with
// synthetic header bytes (these header-only packets are never compared
// against Decode), and verifies that rejection leaves the state untouched so
// the same valid packet can be retried.
func TestTaskPacketSpanRejectBranches(t *testing.T) {
	taskcheck.Run(t, func(C *taskcheck.C) {
		data := loadSpanTestData(t)
		setup := setupSpanDecoder(t, data)

		// Empty / truncated packet.
		checker, err := NewSpanChecker(setup, 7)
		C.Check(err == nil, "NewSpanChecker: %v", err)
		_, err = checker.Submit(nil, 4096)
		C.Check(err != nil && errors.Is(err, ErrSpanTruncated),
			"nil packet: want ErrSpanTruncated, got %v", err)
		C.Check(checker.Position() == 7 && checker.Committed() == 0,
			"truncated packet advanced state: position=%d committed=%d",
			checker.Position(), checker.Committed())

		// Audio flag set: a synthetic header-like byte and the real Vorbis
		// header packets shipped with the package are not audio packets.
		_, err = checker.Submit([]byte{0x01}, 4096)
		C.Check(err != nil && errors.Is(err, ErrSpanNotAudio),
			"byte 0x01 (audio flag set): want ErrSpanNotAudio, got %v", err)
		C.Check(len(data.Headers) == 3, "expected 3 shipped headers, got %d", len(data.Headers))
		_, err = checker.Query(data.Headers[0]) // identification header, type 1
		C.Check(err != nil && errors.Is(err, ErrSpanNotAudio),
			"identification header Query: want ErrSpanNotAudio, got %v", err)
		_, err = checker.Query(data.Headers[2]) // setup header, type 5
		C.Check(err != nil && errors.Is(err, ErrSpanNotAudio),
			"setup header Query: want ErrSpanNotAudio, got %v", err)
		C.Check(checker.Position() == 7 && checker.Committed() == 0,
			"non-audio rejection advanced state: position=%d committed=%d",
			checker.Position(), checker.Committed())

		// Illegal mode: a setup with 3 modes encodes the mode number in
		// ilog(3-1)=2 bits, so mode 3 is representable but outside the table.
		multiChannel := &Decoder{
			channels:   2,
			blocksize:  [2]int{256, 2048},
			headerRead: true,
			setupRead:  true,
		}
		multiChannel.modes = []mode{{blockflag: 0}, {blockflag: 1}, {blockflag: 0}}
		multi, err := NewSpanChecker(multiChannel, 0)
		C.Check(err == nil, "NewSpanChecker for 3-mode setup: %v", err)
		badMode := packBits(0, 1, 1, 0, 0) // audio=0; mode field bits 11 -> 3
		_, err = multi.Submit(badMode, 4096)
		C.Check(err != nil && errors.Is(err, ErrSpanBadMode),
			"mode 3 outside 3-mode table: want ErrSpanBadMode, got %v", err)
		C.Check(multi.Committed() == 0 && multi.Position() == 0,
			"illegal mode advanced state: committed=%d position=%d",
			multi.Committed(), multi.Position())
		// A valid packet for the same setup is accepted afterwards.
		firstShort := packBits(0, 0) // audio=0, mode=0 (short), first packet
		span, err := multi.Submit(firstShort, 0)
		C.Check(err == nil, "valid packet after illegal-mode rejection: %v", err)
		C.Check(span.First && span.Frames == 0 && span.Channels == 2 && span.SampleCount() == 0,
			"multi-channel first span = %+v", span)

		// Missing necessary window bit: 64 modes -> 6 mode bits; a single
		// 0x7E byte holds audio + mode 63 (long) + prev, but not next.
		bigTable := &Decoder{
			channels:   1,
			blocksize:  [2]int{256, 2048},
			headerRead: true,
			setupRead:  true,
		}
		bigTable.modes = make([]mode, 64)
		bigTable.modes[63] = mode{blockflag: 1}
		big, err := NewSpanChecker(bigTable, 0)
		C.Check(err == nil, "NewSpanChecker for 64-mode setup: %v", err)
		truncatedLong := []byte{0x7E}
		_, err = big.Query(truncatedLong)
		C.Check(err != nil && errors.Is(err, ErrSpanTruncated),
			"1-byte long header missing next bit: want ErrSpanTruncated, got %v", err)
		completeLong := []byte{0x7E, 0x00} // the next bit comes from byte 2
		complete, err := big.Query(completeLong)
		C.Check(err == nil, "complete 2-byte long header: %v", err)
		C.Check(complete.LongBlock && complete.PrevWindow == false && complete.NextWindow == false &&
			complete.First && complete.Frames == 0,
			"completed long header span = %+v", complete)

		// Capacity shortage: the packet is not committed, and the exact same
		// packet retried with a sufficient per-channel capacity is accepted.
		capChecker, err := NewSpanChecker(setup, 100)
		C.Check(err == nil, "NewSpanChecker for capacity case: %v", err)
		first, err := capChecker.Submit(packBits(0, 0), 0)
		C.Check(err == nil && first.Frames == 0, "first zero-frame packet with capacity 0: %+v err=%v", first, err)
		shortToLong := packBits(0, 1, 0, 1) // long prev=false next=true -> 576 frames
		_, err = capChecker.Submit(shortToLong, 100)
		C.Check(err != nil && errors.Is(err, ErrSpanCapacity),
			"capacity 100 for 576-frame packet: want ErrSpanCapacity, got %v", err)
		C.Check(capChecker.Position() == 100 && capChecker.Committed() == 1,
			"capacity rejection advanced state: position=%d committed=%d",
			capChecker.Position(), capChecker.Committed())
		_, err = capChecker.Submit(shortToLong, 575)
		C.Check(err != nil && errors.Is(err, ErrSpanCapacity),
			"capacity 575 for 576-frame packet: want ErrSpanCapacity, got %v", err)
		retried, err := capChecker.Submit(shortToLong, 576)
		C.Check(err == nil, "retry identical packet with capacity 576: %v", err)
		C.Check(retried.Frames == 576 && retried.Start == 100 && retried.End == 676 &&
			retried.BlockSize == 2048 && retried.PrevBlockSize == 256 &&
			retried.PrevWindow == false && retried.NextWindow == true,
			"retried short->long span = %+v", retried)
	})
}

// TestTaskPacketSpanWindowConflict builds a sequence with a contradictory
// next-window declaration and verifies the rejection does not pollute the
// following legal continuous input. A contradictory prev flag is covered as
// well.
func TestTaskPacketSpanWindowConflict(t *testing.T) {
	taskcheck.Run(t, func(C *taskcheck.C) {
		data := loadSpanTestData(t)
		setup := setupSpanDecoder(t, data)

		checker, err := NewSpanChecker(setup, 0)
		C.Check(err == nil, "NewSpanChecker: %v", err)

		// First packet: short, establishes overlap with zero output frames.
		first, err := checker.Submit(packBits(0, 0), 4096)
		C.Check(err == nil && first.Frames == 0 && first.BlockSize == 256,
			"first short packet: %+v err=%v", first, err)

		// Short -> long transition: long declares prev=false (matches the
		// short predecessor) and next=true (the following packet is long).
		transition, err := checker.Submit(packBits(0, 1, 0, 1), 4096) // 0x0A
		C.Check(err == nil && transition.Frames == 576,
			"consistent short->long packet: %+v err=%v", transition, err)
		C.Check(checker.Position() == 576 && checker.Committed() == 2,
			"state after transition: position=%d committed=%d",
			checker.Position(), checker.Committed())

		// Contradiction: the previous long declared next=true, but this
		// packet selects a short mode.
		contradictoryShort := packBits(0, 0)
		_, err = checker.Submit(contradictoryShort, 4096)
		C.Check(err != nil && errors.Is(err, ErrSpanWindowConflict),
			"short after long next=true: want ErrSpanWindowConflict, got %v", err)
		_, err = checker.Query(contradictoryShort)
		C.Check(err != nil && errors.Is(err, ErrSpanWindowConflict),
			"Query of contradictory packet: want ErrSpanWindowConflict, got %v", err)
		// Retrying the same contradictory packet against the unchanged
		// committed state must fail the same way.
		_, err = checker.Submit(contradictoryShort, 4096)
		C.Check(err != nil && errors.Is(err, ErrSpanWindowConflict),
			"retry of contradictory packet must still be rejected: %v", err)
		C.Check(checker.Position() == 576 && checker.Committed() == 2,
			"failed contradiction polluted sequence state: position=%d committed=%d",
			checker.Position(), checker.Committed())

		// The legal continuation declared by the previous long: a long
		// packet with prev=true (previous packet is indeed long).
		continuation, err := checker.Submit(packBits(0, 1, 1, 1), 4096) // 0x0E
		C.Check(err == nil, "legal long continuation after conflict: %v", err)
		C.Check(continuation.Frames == 1024 &&
			continuation.Start == 576 && continuation.End == 1600 &&
			continuation.BlockSize == 2048 && continuation.PrevBlockSize == 2048 &&
			continuation.PrevWindow == true && continuation.NextWindow == true,
			"legal continuation span = %+v", continuation)

		// A long closing with next=false, followed by the matching short:
		// the long->short delivery uses the real adjacent lengths (576).
		closingLong, err := checker.Submit(packBits(0, 1, 1, 0), 4096) // 0x06
		C.Check(err == nil && closingLong.Frames == 1024 && closingLong.End == 2624,
			"closing long span = %+v err=%v", closingLong, err)
		closingShort, err := checker.Submit(packBits(0, 0), 4096)
		C.Check(err == nil, "matching short after long next=false: %v", err)
		C.Check(closingShort.Frames == 576 &&
			closingShort.Start == 2624 && closingShort.End == 3200 &&
			closingShort.BlockSize == 256 && closingShort.PrevBlockSize == 2048,
			"long->short closing span = %+v", closingShort)

		// A prev-flag contradiction on a fresh checker: the first packet is
		// short, then a long claiming prev=true must be rejected.
		other, err := NewSpanChecker(setup, 0)
		C.Check(err == nil, "NewSpanChecker #2: %v", err)
		_, err = other.Submit(packBits(0, 0), 4096)
		C.Check(err == nil, "fresh checker first packet: %v", err)
		_, err = other.Submit(packBits(0, 1, 1, 1), 4096) // long prev=true
		C.Check(err != nil && errors.Is(err, ErrSpanWindowConflict),
			"long prev=true after short predecessor: want ErrSpanWindowConflict, got %v", err)
		C.Check(other.Committed() == 1 && other.Position() == 0,
			"prev-flag conflict polluted state: committed=%d position=%d",
			other.Committed(), other.Position())
		// The correct short->long flag combination is accepted afterwards.
		good, err := other.Submit(packBits(0, 1, 0, 1), 4096)
		C.Check(err == nil && good.Frames == 576,
			"correct short->long after failed prev conflict: span=%+v err=%v", good, err)
	})
}

// TestTaskPacketSpanResetIntervals verifies that Reset moves the absolute
// origin to a new start frame while keeping the setup, and that Span values
// returned before the reset remain usable half-open intervals.
func TestTaskPacketSpanResetIntervals(t *testing.T) {
	taskcheck.Run(t, func(C *taskcheck.C) {
		data := loadSpanTestData(t)
		setup := setupSpanDecoder(t, data)

		checker, err := NewSpanChecker(setup, 1000)
		C.Check(err == nil, "NewSpanChecker(start=1000): %v", err)

		firstRun := make([]Span, 4)
		for i := 0; i < 4; i++ {
			span, submitErr := checker.Submit(data.Packets[i], 1<<30)
			C.Check(submitErr == nil, "first run packet %d: %v", i, submitErr)
			firstRun[i] = span
		}
		C.Check(firstRun[0].Start == 1000 && firstRun[0].End == 1000 && firstRun[0].Frames == 0,
			"first run packet 0 = %+v", firstRun[0])
		C.Check(firstRun[1].Start == 1000 && firstRun[1].End == 1128 && firstRun[1].Frames == 128,
			"first run packet 1 = %+v", firstRun[1])
		C.Check(firstRun[2].Start == 1128 && firstRun[2].End == 1256 && firstRun[2].Frames == 128,
			"first run packet 2 = %+v", firstRun[2])
		C.Check(firstRun[3].Start == 1256 && firstRun[3].End == 1832 && firstRun[3].Frames == 576,
			"first run packet 3 = %+v", firstRun[3])

		// Reset to a different absolute position; setup must survive.
		checker.Reset(5000)
		shortBlock, longBlock := checker.BlockSizes()
		C.Check(checker.StartFrame() == 5000 && checker.Position() == 5000 &&
			checker.Committed() == 0,
			"reset state: start=%d position=%d committed=%d",
			checker.StartFrame(), checker.Position(), checker.Committed())
		C.Check(shortBlock == 256 && longBlock == 2048 &&
			checker.ModeCount() == 2 && checker.Channels() == 1,
			"setup changed after reset: blocks=%d/%d modes=%d channels=%d",
			shortBlock, longBlock, checker.ModeCount(), checker.Channels())

		for i := 0; i < 4; i++ {
			span, submitErr := checker.Submit(data.Packets[i], 1<<30)
			C.Check(submitErr == nil, "reset run packet %d: %v", i, submitErr)
			C.Check(span.Frames == firstRun[i].Frames &&
				span.BlockSize == firstRun[i].BlockSize &&
				span.PrevBlockSize == firstRun[i].PrevBlockSize,
				"reset run packet %d geometry changed: %+v vs old %+v",
				i, span, firstRun[i])
		}
		// The four packets deliver 0+128+128+576 = 832 frames.
		C.Check(checker.Position() == 5832,
			"cursor after reset run = %d, want 5832", checker.Position())

		// Intervals built before the reset are value types and still read
		// as the original absolute ranges.
		C.Check(firstRun[1].Start == 1000 && firstRun[1].End == 1128,
			"old interval packet 1 changed: %+v", firstRun[1])
		C.Check(firstRun[3].Start == 1256 && firstRun[3].End == 1832,
			"old interval packet 3 changed: %+v", firstRun[3])
	})
}

// TestTaskPacketSpanQueryNoSideEffects proves that repeated queries on one
// checker do not advance its sequence state and, crucially, never touch the
// backing Decoder's PCM overlap or spectral processing buffers. A real
// Decode call on a second Decoder is used as a positive control that the
// inspected metrics do move when the full decode path runs.
func TestTaskPacketSpanQueryNoSideEffects(t *testing.T) {
	taskcheck.Run(t, func(C *taskcheck.C) {
		data := loadSpanTestData(t)
		dec := setupSpanDecoder(t, data)

		C.Check(!dec.hasOverlap, "setup-only Decoder already hasOverlap=true")
		C.Check(dec.floorBuffer == nil, "setup-only Decoder already allocated floorBuffer")
		C.Check(overlapNonZero(dec) == 0, "setup-only Decoder overlap has nonzero samples")

		checker, err := NewSpanChecker(dec, 0)
		C.Check(err == nil, "NewSpanChecker: %v", err)

		first, err := checker.Submit(data.Packets[0], 4096)
		C.Check(err == nil && first.Frames == 0, "submit first packet: %+v err=%v", first, err)

		// Repeated queries of the currently next packet are identical and
		// leave the committed cursor untouched.
		for repetition := 0; repetition < 3; repetition++ {
			queried, queryErr := checker.Query(data.Packets[1])
			C.Check(queryErr == nil, "repeat query %d of packet 1: %v", repetition, queryErr)
			C.Check(queried.Frames == 128 && queried.Start == 0 && queried.End == 128,
				"repeat query %d of packet 1 = %+v", repetition, queried)
		}
		C.Check(checker.Position() == 0 && checker.Committed() == 1,
			"queries advanced checker state: position=%d committed=%d",
			checker.Position(), checker.Committed())

		// The query preview equals the span returned by the later commit.
		preview, err := checker.Query(data.Packets[1])
		C.Check(err == nil, "preview Query packet 1: %v", err)
		committed, err := checker.Submit(data.Packets[1], 4096)
		C.Check(err == nil, "Submit packet 1: %v", err)
		C.Check(preview == committed, "Query preview %+v != Submit result %+v", preview, committed)
		C.Check(checker.Position() == 128 && checker.Committed() == 2,
			"state after commit: position=%d committed=%d",
			checker.Position(), checker.Committed())

		// Further repeated queries against the advanced state are stable.
		for _, index := range []int{2, 3} {
			q1, err1 := checker.Query(data.Packets[index])
			q2, err2 := checker.Query(data.Packets[index])
			C.Check(err1 == nil && err2 == nil, "packet %d query errors: %v / %v", index, err1, err2)
			C.Check(q1 == q2, "packet %d repeated queries returned different spans", index)
		}
		C.Check(checker.Position() == 128 && checker.Committed() == 2,
			"post-query checker state moved: position=%d committed=%d",
			checker.Position(), checker.Committed())

		// The Decoder that supplied the setup never entered decodePacket:
		// its PCM overlap was not advanced and no floor/residue working
		// buffer was allocated or written.
		C.Check(!dec.hasOverlap, "checker usage set Decoder.hasOverlap (PCM overlap advanced)")
		C.Check(dec.floorBuffer == nil,
			"checker usage allocated Decoder.floorBuffer (floor/residue path ran)")
		C.Check(overlapNonZero(dec) == 0,
			"checker usage wrote Decoder.overlap: %d nonzero samples", overlapNonZero(dec))
		residueNonZero := 0
		for _, buffer := range dec.residueBuffer {
			for _, sample := range buffer {
				if sample != 0 {
					residueNonZero++
				}
			}
		}
		C.Check(residueNonZero == 0, "checker usage touched residue buffers: %d nonzero samples", residueNonZero)

		// Positive control: the genuine decode entry flips the same metrics.
		reference := setupSpanDecoder(t, data)
		output, decodeErr := reference.Decode(data.Packets[0])
		C.Check(decodeErr == nil, "positive-control Decode packet 0: %v", decodeErr)
		C.Check(len(output) == 0, "first Decode packet should yield zero samples, got %d", len(output))
		C.Check(reference.hasOverlap, "real Decode did not set hasOverlap")
		C.Check(reference.floorBuffer != nil, "real Decode did not allocate floorBuffer")
		C.Check(overlapNonZero(reference) > 0, "real Decode left the PCM overlap empty")
	})
}
