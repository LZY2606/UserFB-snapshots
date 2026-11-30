package vorbis

import "errors"

// Errors returned by PacketSpan. A failed call never commits the packet,
// so the same packet can be retried unchanged after the problem is fixed.
var (
	errSpanHeaders    = errors.New("vorbis: packet span requires a decoder with headers read")
	errSpanNotAudio   = errors.New("vorbis: packet is not an audio packet")
	errSpanMode       = errors.New("vorbis: invalid mode in packet header")
	errSpanHeaderBits = errors.New("vorbis: packet header is missing required bits")
	errSpanWindow     = errors.New("vorbis: inconsistent adjacent window flags")
	errSpanCapacity   = errors.New("vorbis: packet output exceeds the buffer capacity")
)

// Span describes the output a single vorbis audio packet contributes.
//
// Start and End form a half-open interval of PCM frame positions per
// channel, measured relative to the start frame given to NewPacketSpan.
// The first packet of a stream always has Start == End.
// BlockSize is the block size of the packet itself, PreviousBlockSize the
// block size of the previously committed packet (zero for the first one).
type Span struct {
	Start             int64
	End               int64
	BlockSize         int
	PreviousBlockSize int
}

// PacketSpan inspects the header bits of vorbis audio packets to determine
// how many PCM frames each packet will deliver and where they belong.
//
// It only reads the audio flag, the mode and, for long blocks, the two
// neighboring window flags. It does not decode floors or residues, does not
// run an MDCT and never touches audio samples. The delivery logic is the
// same as Decoder.decodePacket's, including the handling of transitions
// between short and long blocks.
//
// A successful header inspection only proves that the timing fields are
// valid. The full packet still has to be passed to a Decoder to validate and
// decode the rest of the compressed data.
type PacketSpan struct {
	blocksize [2]int
	modes     []mode
	offset    int

	// frame is the absolute position of the next output interval's start.
	frame int64

	hasPrev   bool
	prevLong  bool
	prevNext  bool // only meaningful when prevLong is true
	prevBlock int
}

// NewPacketSpan creates a PacketSpan from a decoder whose setup header has
// been read. The short and long block sizes and the mode table are taken
// from the decoder's setup and snapshot, so later decoder use does not
// affect the span. startFrame is the absolute PCM frame position of the
// first output interval.
func (d *Decoder) NewPacketSpan(startFrame int64) (*PacketSpan, error) {
	if !d.HeadersRead() {
		return nil, errSpanHeaders
	}
	return &PacketSpan{
		blocksize: d.blocksize,
		modes:     append([]mode(nil), d.modes...),
		offset:    d.blocksize[1]/4 - d.blocksize[0]/4,
		frame:     startFrame,
	}, nil
}

// Reset forgets all committed packets and sets a new absolute start frame.
// The setup (block sizes and mode table) is kept. Span values returned by
// earlier calls are plain values and remain usable.
func (s *PacketSpan) Reset(startFrame int64) {
	s.frame = startFrame
	s.hasPrev = false
	s.prevLong = false
	s.prevNext = false
	s.prevBlock = 0
}

// Frame returns the absolute frame position at which the next committed
// packet's output interval will start.
func (s *PacketSpan) Frame() int64 { return s.frame }

// Query inspects a packet without committing it. It performs the same header
// parsing and window consistency checks as Append and returns the span the
// packet would get if it were committed next. Repeated calls do not advance
// the span's position and leave any Decoder's overlap state untouched.
func (s *PacketSpan) Query(packet []byte) (Span, error) {
	return s.inspect(packet, false, 0)
}

// Append inspects and commits a packet. capacity is the maximum number of
// PCM frames per channel the caller can hold for the packet's output; the
// call is rejected without committing if the packet delivers more.
func (s *PacketSpan) Append(packet []byte, capacity int) (Span, error) {
	return s.inspect(packet, true, capacity)
}

func (s *PacketSpan) inspect(packet []byte, commit bool, capacity int) (Span, error) {
	r := newBitReader(packet)

	audio := r.ReadBool()
	modeNumber := r.Read8(ilog(len(s.modes) - 1))
	if int(modeNumber) >= len(s.modes) {
		return Span{}, errSpanMode
	}
	mode := s.modes[modeNumber]
	longWindow := mode.blockflag == 1
	blocksize := s.blocksize[mode.blockflag]
	windowPrev, windowNext := false, false
	if longWindow {
		windowPrev = r.ReadBool()
		windowNext = r.ReadBool()
	}
	if r.EOF() {
		return Span{}, errSpanHeaderBits
	}
	if audio {
		return Span{}, errSpanNotAudio
	}

	if s.hasPrev {
		if longWindow {
			// The previous boundary must be described identically by
			// both neighbors: a long predecessor's next flag has to
			// match this packet's prev flag; a short predecessor
			// implicitly means a short boundary.
			wantPrev := false
			if s.prevLong {
				wantPrev = s.prevNext
			}
			if windowPrev != wantPrev {
				return Span{}, errSpanWindow
			}
		} else if s.prevLong && s.prevNext {
			// A short packet implicitly has a short previous boundary,
			// so a long predecessor may not declare a long next window.
			return Span{}, errSpanWindow
		}
	}

	n := 0
	if s.hasPrev {
		n = blocksize / 2
		if longWindow && !windowPrev {
			n -= s.offset
		}
		if !longWindow && s.prevLong {
			n += s.offset
		}
	}
	if commit && capacity < n {
		return Span{}, errSpanCapacity
	}

	span := Span{
		Start:             s.frame,
		End:               s.frame + int64(n),
		BlockSize:         blocksize,
		PreviousBlockSize: s.prevBlock,
	}
	if commit {
		s.frame = span.End
		s.hasPrev = true
		s.prevLong = longWindow
		s.prevNext = windowNext
		s.prevBlock = blocksize
	}
	return span, nil
}
