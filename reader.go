package oggvorbis

import (
	"errors"
	"io"

	"github.com/jfreymuth/vorbis"
)

// A Reader can read audio from an ogg/vorbis file.
//
// A file may contain a single logical vorbis stream or a chain of several
// independent streams concatenated in one physical file (as produced by some
// recording archives). Every segment is decoded on its own and the PCM is
// exposed in one continuous, global sample coordinate space: frame positions
// never reset when a new segment starts. All segments must share the first
// segment's sample rate and channel count; no resampling or channel conversion
// is performed.
//
// When the underlying reader implements io.ReadSeeker, NewReader builds a
// page/segment index that supports SetPosition. The index stores framing
// metadata and the per-segment vorbis header packets only; it never caches
// decoded PCM or the full compressed payload.
type Reader struct {
	r   oggReader
	dec vorbis.Decoder
	idx *containerIndex

	// Global coordinates. segBase is the number of frames preceding the
	// current segment; local counts the frames produced in the current one.
	// Position() derives the global next-frame position from these plus the
	// decoded buffer and skip offset.
	segBase int64
	local   int64

	buffer  []float32
	origBuf []float32
	toSkip  int

	// File-level information captured from the first segment. It is reported
	// for the whole file even after playback moves into another segment whose
	// own bitrate or comment header differs.
	firstBitrate vorbis.Bitrate
	firstComment vorbis.CommentHeader

	length          int64
	seekable        bool
	eof             bool
	pendingBoundary bool
}

// NewReader creates a new Reader.
// Some of the returned reader's methods will only work if in also implements
// io.Seeker (in particular SetPosition and a known Length before EOF).
func NewReader(in io.Reader) (*Reader, error) {
	r := new(Reader)
	r.r.source = in
	r.r.seeker, _ = in.(io.Seeker)

	if r.r.seeker != nil {
		idx, err := buildIndex(in.(io.ReadSeeker))
		if err != nil {
			return nil, err
		}
		r.idx = idx
		r.seekable = true
		r.length = idx.length
		if _, err := r.r.seeker.Seek(0, io.SeekStart); err != nil {
			return nil, err
		}
	}
	if err := r.beginSegment(); err != nil {
		return nil, err
	}
	// File-level information is fixed by the first segment.
	r.firstBitrate = r.dec.Bitrate
	r.firstComment = r.dec.CommentHeader
	return r, nil
}

// beginSegment reads the three vorbis headers of the current logical stream
// and decodes the first two audio packets so the decoder overlap state is
// established, exactly as a standalone stream would require.
func (r *Reader) beginSegment() error {
	r.dec = vorbis.Decoder{}
	for i := 0; i < 3; i++ {
		packet, err := r.r.NextPacket()
		if err != nil {
			return noEOF(err)
		}
		if err := r.dec.ReadHeader(packet); err != nil {
			return err
		}
	}
	r.origBuf = make([]float32, r.dec.BufferSize())

	// Read the first packets until actual samples are available. The first
	// audio packet produces no output on its own, see:
	// https://xiph.org/vorbis/doc/Vorbis_I_spec.html#x1-132000A.2
	if err := r.fillBuffer(); err != nil {
		return err
	}
	// Only trust a page's granule when a full page of packets has been
	// consumed: a page without a complete packet, or one whose granule is
	// unknown (-1), cannot establish sample position zero.
	if r.r.packetFinishesPage() {
		if granule := r.r.currentGranule(); granule >= 0 {
			offset := granule - r.local
			if offset < 0 {
				drop := int(-offset) * r.Channels()
				if drop > len(r.buffer) {
					drop = len(r.buffer)
				}
				r.buffer = r.buffer[drop:]
			}
			r.local = granule
		}
	}
	return nil
}

// advanceSegment finishes the current logical stream and starts the next one.
// It returns io.EOF at the physical end of the file.
func (r *Reader) advanceSegment() error {
	r.pendingBoundary = false
	more, err := r.r.NextSegment()
	if err != nil {
		return err
	}
	if !more {
		r.eof = true
		if !r.seekable {
			// The physical EOF is now confirmed, so the total length is known.
			r.length = r.segBase + r.local
		}
		return io.EOF
	}
	r.segBase += r.local
	r.local = 0
	r.buffer = nil
	r.toSkip = 0
	return r.beginSegment()
}

// SampleRate returns the sample rate of the vorbis stream.
// For chained files this is determined by the first segment and stays
// constant across the whole file.
func (r *Reader) SampleRate() int { return r.dec.SampleRate() }

// Channels returns the number of channels of the vorbis stream.
// For chained files this is determined by the first segment.
func (r *Reader) Channels() int { return r.dec.Channels() }

// Bitrate returns a struct containing information about the bitrate.
// For chained files it reflects the first segment and does not change when
// playback moves into another segment.
func (r *Reader) Bitrate() vorbis.Bitrate { return r.firstBitrate }

// CommentHeader returns a struct containing info from the comment header.
// For chained files it reflects the first segment and does not change when
// playback moves into another segment.
func (r *Reader) CommentHeader() vorbis.CommentHeader { return r.firstComment }

// Position returns the current position in frames (one frame is Channels()
// interleaved values). It is always the global position of the next frame and
// never moves backwards due to page readahead, decoding buffers or the
// per-segment granule position restarting at zero.
func (r *Reader) Position() int64 {
	buffered := int64(len(r.buffer) / r.Channels())
	skip := int64(r.toSkip / r.Channels())
	return r.segBase + r.local - buffered + skip
}

// Length returns the length of the audio data in frames.
// A return value of zero means the length is unknown, which is always the case
// for a non-seekable input until the physical EOF has been reached. For a
// seekable input the index provides the sum of the trimmed segment lengths.
func (r *Reader) Length() int64 { return r.length }

// SetPosition seeks to a frame position in the global coordinate space.
// It returns an error if the underlying reader is not seekable, or if pos is
// negative. A position at or beyond the length leaves the reader at EOF; a
// later backwards seek remains possible.
func (r *Reader) SetPosition(pos int64) error {
	if r.r.seeker == nil {
		return errors.New("oggvorbis: reader is not seekable")
	}
	if pos < 0 {
		return errors.New("oggvorbis: negative position")
	}
	if pos >= r.length {
		// Mirror the legacy behavior of parking at the end without decoding.
		r.r = oggReader{source: r.r.source, seeker: r.r.seeker}
		r.buffer = nil
		r.toSkip = 0
		r.eof = true
		r.pendingBoundary = false
		r.segBase = r.length
		r.local = 0
		return nil
	}
	return r.indexedSeek(pos)
}

// Read reads and decodes audio data and stores the result in p.
//
// It returns the number of values decoded (number of frames * channels) and
// any error encountered, similarly to an io.Reader's Read method. A single
// call may span a chain boundary; it may also return the samples already
// decoded and surface a boundary error on the following call.
//
// The number of values produced will always be a multiple of Channels().
func (r *Reader) Read(p []float32) (int, error) {
	if r.eof && len(r.buffer) == 0 {
		return 0, io.EOF
	}
	if len(p) == 0 {
		return 0, nil
	}
	if len(p)%r.Channels() != 0 {
		p = p[:len(p)/r.Channels()*r.Channels()]
	}
	out := p
	total := 0
	var err error
	if r.toSkip > 0 {
		if err = r.skip(); err != nil {
			return 0, err
		}
	}
	// One drain loop. Any samples already decoded (including the first packet
	// of a freshly entered segment, which beginSegment leaves in r.buffer) are
	// always emitted before another packet is decoded, so crossing a chain
	// boundary never reorders or drops frames.
	for len(p) > 0 && err == nil {
		if len(r.buffer) > 0 {
			n := copy(p, r.buffer)
			r.buffer = r.buffer[n:]
			p = p[n:]
			total += n
			continue
		}
		// A vorbis packet always needs a full BufferSize destination. When the
		// caller's slice is smaller, decode one packet into the backing buffer
		// and serve it from there on the next iteration.
		if len(p) < len(r.origBuf) {
			err = r.fillBuffer()
			continue
		}
		var n int
		n, err = r.read(p)
		if n > 0 {
			p = p[n:]
			total += n
		}
	}
	for i := range out[:total] {
		if out[i] > 1 {
			out[i] = 1
		} else if out[i] < -1 {
			out[i] = -1
		}
	}
	return total, err
}

func (r *Reader) fillBuffer() error {
	if len(r.buffer) > 0 {
		// A chain transition in read() may have already decoded the new
		// segment's first samples here.
		return nil
	}
	n, err := r.read(r.origBuf)
	if err != nil {
		if n > 0 {
			r.buffer = r.origBuf[:n]
		}
		return err
	}
	if n == 0 {
		// read crossed a segment boundary and prefilled r.buffer, or produced
		// an empty packet; either way retry without overwriting the buffer.
		if len(r.buffer) > 0 {
			return nil
		}
		return r.fillBuffer()
	}
	r.buffer = r.origBuf[:n]
	return nil
}

// read decodes a single vorbis packet, transparently crossing chain
// boundaries. Segment-local granule positions only trim the tail of the
// segment's final packet.
func (r *Reader) read(p []float32) (int, error) {
	if r.pendingBoundary {
		if err := r.advanceSegment(); err != nil {
			return 0, err
		}
		// beginSegment has already decoded the segment's first samples into
		// r.buffer; return without decoding another packet so the caller drains
		// them in the correct order.
		return 0, nil
	}
	packet, err := r.r.NextPacket()
	if err == errSegmentBoundary {
		// The previous segment's final page was already consumed; move into the
		// next one and let the caller drain its prefilled first samples.
		r.pendingBoundary = true
		if err := r.advanceSegment(); err != nil {
			return 0, err
		}
		return 0, nil
	}
	if err != nil {
		return 0, err
	}
	out, err := r.dec.DecodeInto(packet, p)
	n := len(out)
	frames := n / r.Channels()
	r.local += int64(frames)
	if r.r.lastPacket {
		if r.r.compatEOF {
			// A final segment without an EOS page keeps every frame the
			// available packets decode; its granule only reports the length.
			r.pendingBoundary = true
			return n, err
		}
		// A real EOS granule trims the padding of this segment's final
		// packet against its own end; the next segment rebuilds its headers.
		if discard := r.local - r.r.endGranule; discard > 0 {
			n -= int(discard) * r.Channels()
			frames -= int(discard)
		}
		r.local = r.r.endGranule
		r.pendingBoundary = true
	}
	return n, err
}

func (r *Reader) skip() error {
	for r.toSkip > 0 {
		if len(r.buffer) == 0 {
			if err := r.fillBuffer(); err != nil {
				return err
			}
		}
		n := len(r.buffer)
		if n > r.toSkip {
			n = r.toSkip
		}
		r.buffer = r.buffer[n:]
		r.toSkip -= n
	}
	return nil
}
