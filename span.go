package vorbis

import (
	"errors"
	"fmt"
)

// Errors returned by the packet span checker. The checker only parses the
// first header bits of an audio packet; a nil error means the time-range
// fields are consistent, not that the whole compressed packet is valid.
var (
	// ErrSpanMissingSetup is returned when a checker is created from a
	// Decoder whose identification/setup headers have not been read.
	ErrSpanMissingSetup = errors.New("vorbis/span: decoder setup (short/long block sizes and mode table) is not available")

	// ErrSpanNotAudio is returned when the packet's audio flag is set
	// (the first bit is 1), i.e. the packet is a Vorbis header packet or
	// otherwise not an audio packet.
	ErrSpanNotAudio = errors.New("vorbis/span: packet is not an audio packet")

	// ErrSpanBadMode is returned when the mode number read from the packet
	// is outside the Decoder's mode table.
	ErrSpanBadMode = errors.New("vorbis/span: illegal mode number")

	// ErrSpanTruncated is returned when the packet ends before the audio
	// flag, mode number or the long-block window bits have been read.
	ErrSpanTruncated = errors.New("vorbis/span: packet is missing required header bits")

	// ErrSpanWindowConflict is returned when the window flags of a long
	// packet contradict the block type or declared next flag of the
	// previously committed packet.
	ErrSpanWindowConflict = errors.New("vorbis/span: adjacent window flags contradict the committed packet sequence")

	// ErrSpanCapacity is returned by Submit when the caller's buffer cannot
	// hold the number of per-channel frames the packet would deliver.
	ErrSpanCapacity = errors.New("vorbis/span: per-channel frame capacity is too small")
)

// Span is the half-open absolute output-frame range [Start, End) planned
// for one packet, together with the block lengths of the current and the
// previous committed packet.
//
// Frames counts PCM frames per channel. The interleaved float slice handed
// to Decode/DecodeInto contains Frames*Channels samples. For the very first
// packet of a sequence Frames is zero: it only establishes the overlap
// state, exactly as the first Decode call on a fresh Decoder does.
type Span struct {
	// Start is the absolute frame index of the first delivered frame
	// (inclusive).
	Start int64
	// End is the absolute frame index one past the last delivered frame
	// (exclusive).
	End int64

	// Frames is End-Start, the number of PCM frames delivered per channel.
	Frames int
	// Channels is the number of channels of the setup the checker was
	// created from.
	Channels int

	// BlockSize is the block length of the current packet (blocksize[0] for
	// a short block, blocksize[1] for a long block).
	BlockSize int
	// PrevBlockSize is the block length of the previously committed packet.
	// It is zero for the first packet of a sequence.
	PrevBlockSize int

	// LongBlock reports whether the current packet selects a long mode.
	LongBlock bool
	// PrevLongBlock reports whether the previously committed packet was
	// a long block.
	PrevLongBlock bool

	// PrevWindow is the current long packet's previous-window flag. It is
	// false for short packets.
	PrevWindow bool
	// NextWindow is the current long packet's next-window flag. It is
	// false for short packets.
	NextWindow bool

	// First is true for the first committed packet, which delivers no
	// frames and only establishes overlap.
	First bool
}

// SampleCount returns the number of interleaved float samples covered by
// the span (Frames*Channels).
func (s Span) SampleCount() int {
	return s.Frames * s.Channels
}

// SpanChecker is a lightweight packet-header duration planner. It obtains
// the short/long block sizes and the mode table from a normally configured
// Decoder, but it only parses the audio flag, the mode number and the two
// adjacent-window bits of long blocks. It never decodes floors or residues,
// never runs the MDCT and never touches audio samples or the Decoder's PCM
// overlap buffers.
//
// Query computes the span a packet would produce without changing the
// checker state, so the same packet may be queried repeatedly. Submit
// validates the header and the adjacency rules, checks the caller's
// per-channel capacity and only then advances the sequence state. Any
// rejected Submit leaves the state untouched, so the packet can be retried
// (for example with a larger buffer). Reset starts a new sequence at another
// absolute frame while keeping the setup.
type SpanChecker struct {
	channels   int
	shortBlock int
	longBlock  int
	modeBits   uint
	// modeLong[i] reports whether mode i uses a long block.
	modeLong []bool

	// Committed sequence state.
	start     int64
	cursor    int64
	committed int
	prevBlock int
	prevLong  bool
	// prevNext is the next-window flag declared by the previous committed
	// long packet. It is only meaningful when prevLong is true.
	prevNext bool
}

// NewSpanChecker creates a SpanChecker using the setup of d (the
// identification and setup headers must have been read) and sets the
// absolute frame index of the first output frame of the sequence to
// startFrame. The setup values are copied; the Decoder is not retained and
// no Decoder state is modified.
func NewSpanChecker(d *Decoder, startFrame int64) (*SpanChecker, error) {
	if d == nil || !d.HeadersRead() {
		return nil, ErrSpanMissingSetup
	}
	if d.blocksize[0] <= 0 || d.blocksize[1] <= 0 || len(d.modes) == 0 || d.channels <= 0 {
		return nil, ErrSpanMissingSetup
	}
	c := &SpanChecker{
		channels:   d.channels,
		shortBlock: d.blocksize[0],
		longBlock:  d.blocksize[1],
		modeBits:   ilog(len(d.modes) - 1),
		modeLong:   make([]bool, len(d.modes)),
		start:      startFrame,
		cursor:     startFrame,
	}
	for i, m := range d.modes {
		c.modeLong[i] = m.blockflag == 1
	}
	return c, nil
}

// StartFrame returns the absolute start frame the current sequence was
// initialized (or last reset) with.
func (c *SpanChecker) StartFrame() int64 { return c.start }

// Position returns the absolute frame index where the next committed
// packet's interval starts.
func (c *SpanChecker) Position() int64 { return c.cursor }

// Committed returns the number of packets committed to the current sequence.
func (c *SpanChecker) Committed() int { return c.committed }

// Channels returns the number of channels from the setup.
func (c *SpanChecker) Channels() int { return c.channels }

// BlockSizes returns the configured short and long block lengths.
func (c *SpanChecker) BlockSizes() (shortBlock, longBlock int) {
	return c.shortBlock, c.longBlock
}

// ModeCount returns the number of modes in the setup mode table.
func (c *SpanChecker) ModeCount() int { return len(c.modeLong) }

// Reset discards the committed sequence state and starts a new sequence
// whose first absolute output frame is startFrame. The block sizes and mode
// table extracted from the Decoder are kept. Span values returned by earlier
// commits are plain values and remain valid.
func (c *SpanChecker) Reset(startFrame int64) {
	c.start = startFrame
	c.cursor = startFrame
	c.committed = 0
	c.prevBlock = 0
	c.prevLong = false
	c.prevNext = false
}

// spanHeader is the subset of a packet header the checker understands.
type spanHeader struct {
	mode int
	long bool
	prev bool // long blocks only: previous window is long
	next bool // long blocks only: next window is long
}

// parseHeader reads exactly the bits decodePacket reads before the floor and
// residue decoders take over: the audio flag, the mode number and, for long
// modes, the two window flags. The bitReader reports a read past the end via
// EOF; a sticky EOF therefore means a required header bit was missing.
func (c *SpanChecker) parseHeader(packet []byte) (spanHeader, error) {
	r := newBitReader(packet)
	if r.ReadBool() {
		return spanHeader{}, ErrSpanNotAudio
	}
	modeNumber := int(r.Read8(c.modeBits))
	if modeNumber >= len(c.modeLong) {
		return spanHeader{}, fmt.Errorf("%w: mode %d is not in the %d-mode table",
			ErrSpanBadMode, modeNumber, len(c.modeLong))
	}
	h := spanHeader{mode: modeNumber, long: c.modeLong[modeNumber]}
	if h.long {
		h.prev = r.ReadBool()
		h.next = r.ReadBool()
	}
	if r.EOF() {
		return spanHeader{}, ErrSpanTruncated
	}
	return h, nil
}

// deliveryFrames reproduces the output-range (n) calculation of
// (*Decoder).decodePacket for a packet that follows an already established
// overlap. The first packet of a sequence delivers zero frames.
func (c *SpanChecker) deliveryFrames(h spanHeader, first bool) int {
	if first {
		// decodePacket only computes and copies output when d.hasOverlap is
		// already true; the first Decode call merely builds the overlap.
		return 0
	}
	// Same offset as decodePacket: d.blocksize[1]/4 - d.blocksize[0]/4.
	offset := c.longBlock/4 - c.shortBlock/4
	if h.long {
		// n = blocksize/2; a long block whose previous window is short
		// gives up the offset samples at the start.
		n := c.longBlock / 2
		if !h.prev {
			n -= offset
		}
		return n
	}
	// Short block: n = blocksize/2, plus the offset when the previous
	// block was long (decodePacket's d.overlapShort is false in that case).
	n := c.shortBlock / 2
	if c.prevLong {
		n += offset
	}
	return n
}

// plan parses the packet and computes the span for the current committed
// state without mutating it.
func (c *SpanChecker) plan(packet []byte) (Span, spanHeader, error) {
	h, err := c.parseHeader(packet)
	if err != nil {
		return Span{}, h, err
	}
	first := c.committed == 0

	// Cross-packet window consistency. The Decoder itself does not check
	// these, but a duration planner must not treat contradictory adjacent
	// window declarations as a continuous sequence. The first packet has
	// no predecessor and is not checked.
	if !first {
		if h.long && h.prev != c.prevLong {
			return Span{}, h, fmt.Errorf("%w: long packet prev flag is %v but the previous committed packet was long=%v",
				ErrSpanWindowConflict, h.prev, c.prevLong)
		}
		if c.prevLong && c.prevNext != h.long {
			return Span{}, h, fmt.Errorf("%w: previous long packet declared next=%v but this packet is long=%v",
				ErrSpanWindowConflict, c.prevNext, h.long)
		}
	}

	frames := c.deliveryFrames(h, first)
	blockSize := c.shortBlock
	if h.long {
		blockSize = c.longBlock
	}
	s := Span{
		Start:         c.cursor,
		End:           c.cursor + int64(frames),
		Frames:        frames,
		Channels:      c.channels,
		BlockSize:     blockSize,
		PrevBlockSize: c.prevBlock,
		LongBlock:     h.long,
		PrevLongBlock: c.prevLong && !first,
		PrevWindow:    h.prev,
		NextWindow:    h.next,
		First:         first,
	}
	return s, h, nil
}

// Query parses packet and returns the half-open output span that Submit
// would return for it, using the current committed sequence state. It does
// not advance the state, so repeated queries of the same packet (or queries
// interleaved with other queries) always give the same result.
func (c *SpanChecker) Query(packet []byte) (Span, error) {
	s, _, err := c.plan(packet)
	return s, err
}

// Submit validates packet against the current sequence, checks that
// maxFramesPerChannel is at least the number of frames the packet delivers
// per channel and then commits the packet: the returned span becomes the
// next interval and the packet's block type/window flags become the
// predecessor state for the following packet.
//
// If the packet is not an audio packet, has an illegal mode or missing
// header bits, contradicts the adjacent window state, or the capacity is
// insufficient, no state is changed and the same packet may be submitted
// again (for instance with a larger capacity).
func (c *SpanChecker) Submit(packet []byte, maxFramesPerChannel int) (Span, error) {
	s, h, err := c.plan(packet)
	if err != nil {
		return Span{}, err
	}
	if maxFramesPerChannel < s.Frames {
		return Span{}, fmt.Errorf("%w: packet delivers %d frames per channel but capacity is %d",
			ErrSpanCapacity, s.Frames, maxFramesPerChannel)
	}
	c.cursor = s.End
	c.committed++
	c.prevBlock = s.BlockSize
	c.prevLong = h.long
	c.prevNext = h.next
	return s, nil
}
