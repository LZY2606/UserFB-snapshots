// Copyright 2017 Hajime Hoshi
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package mp3

import (
	"encoding/binary"
	"errors"
	"io"

	"github.com/hajimehoshi/go-mp3/internal/consts"
	"github.com/hajimehoshi/go-mp3/internal/frameheader"
)

// freeFormatLookahead is the maximum number of compressed bytes a Decoder
// buffers while looking for the three frame headers that lock a free-format
// stream. The largest legal frame is 2000 bytes, so three frames (and a
// little slack for a leading sync search) always fit.
const freeFormatLookahead = 8192

// freeMinFrameSize and freeMaxFrameSize bound the padding-free frame length
// of a supported free-format stream.
const (
	freeMinFrameSize = 64
	freeMaxFrameSize = 2000
)

// freeCandidate is a frame-header-shaped word found inside the look-ahead
// window. It may be a real frame header or an accidental sync inside
// main-data, so it is only trusted once the spacing rule confirms it.
type freeCandidate struct {
	pos int
	h   frameheader.FrameHeader
}

// detectFreeFormat peeks at the first frame header to decide whether the
// source is a free-format (bitrate index 0) stream. When it is, the frame
// length is discovered by lockFreeFormat and remembered on the decoder. The
// source is left positioned at the first locked frame header.
func (d *Decoder) detectFreeFormat() error {
	hdr := make([]byte, 4)
	n, err := d.source.ReadFull(hdr)
	if err != nil {
		if err == io.EOF {
			if n == 0 {
				return io.EOF
			}
			return &consts.UnexpectedEOF{At: "free format detection"}
		}
		return err
	}
	h := frameheader.FrameHeader(binary.BigEndian.Uint32(hdr))
	// Hand every byte straight back; locking re-reads the stream in order.
	d.source.Unread(hdr[:n])

	if !h.IsValid() || h.Layer() != consts.Layer3 || h.BitrateIndex() != 0 {
		return nil
	}
	if h.ID() != consts.Version1 && h.ID() != consts.Version2 {
		// MPEG-2.5 is out of scope; let the regular path report it.
		return nil
	}

	base, lockPos, err := lockFreeFormat(d.source)
	if err != nil {
		return err
	}
	d.freeBaseSize = base
	d.freeLockPos = lockPos
	return nil
}

// lockFreeFormat reads at most freeFormatLookahead bytes and confirms the
// frame length from three consecutive compatible frame headers.
//
// A sync word can legitimately appear in main-data, so the frame length
// cannot be inferred from the distance to the next candidate header. A
// candidate is accepted only when the next two compatible headers sit at
// distances that agree once each header's own padding bit is accounted for.
// Candidates that fail are skipped and the search continues. On success the
// look-ahead bytes are returned to the source in their original order, with
// any bytes preceding the first header discarded. The returned lock position
// is the logical offset of the first confirmed header within the stream.
func lockFreeFormat(s *source) (baseSize int, lockPos int64, err error) {
	win := make([]byte, 0, freeFormatLookahead)
	chunk := make([]byte, 256)
	for len(win) < freeFormatLookahead {
		n, rerr := s.ReadFull(chunk)
		win = append(win, chunk[:n]...)
		if rerr != nil {
			if rerr != io.EOF {
				return 0, 0, rerr
			}
			break
		}
	}

	cands := make([]freeCandidate, 0)
	byPos := make(map[int]int)
	for i := 0; i+4 <= len(win); i++ {
		h := frameheader.FrameHeader(binary.BigEndian.Uint32(win[i : i+4]))
		if !h.IsValid() || h.Layer() != consts.Layer3 || h.BitrateIndex() != 0 {
			continue
		}
		if h.ID() != consts.Version1 && h.ID() != consts.Version2 {
			continue
		}
		byPos[i] = len(cands)
		cands = append(cands, freeCandidate{pos: i, h: h})
	}

	for ai := 0; ai < len(cands); ai++ {
		a := cands[ai]
		for bi := ai + 1; bi < len(cands); bi++ {
			b := cands[bi]
			if !freeCompatible(a.h, b.h) {
				continue
			}
			base := b.pos - a.pos - a.h.PaddingBit()
			if base < freeMinFrameSize || base > freeMaxFrameSize {
				continue
			}
			ci, ok := byPos[b.pos+base+b.h.PaddingBit()]
			if !ok || ci <= bi {
				continue
			}
			c := cands[ci]
			if !freeCompatible(a.h, c.h) {
				continue
			}
			// Three compatible headers with matching padding-adjusted
			// spacing: the framing is locked.
			s.Unread(win)
			// Discard any bytes that preceded the first locked header
			// (e.g. a leading sync search), landing on that header.
			skip := make([]byte, a.pos)
			if _, err := s.ReadFull(skip); err != nil {
				return 0, 0, err
			}
			// s.pos is the absolute logical position of the first header.
			return base, s.pos, nil
		}
	}

	// Hand everything back untouched so callers erroring out do not lose
	// bytes, even though no decoder can continue from here.
	s.Unread(win)
	return 0, 0, errors.New("mp3: could not lock free bitrate framing: need three consecutive compatible frame headers")
}

// freeCompatible reports whether two free-format headers describe the same
// fixed stream parameters. Version, sampling rate and channel count never
// change inside a supported stream; per-frame bits such as padding or the
// protection bit are intentionally not compared.
func freeCompatible(a, b frameheader.FrameHeader) bool {
	return a.ID() == b.ID() &&
		a.SamplingFrequency() == b.SamplingFrequency() &&
		a.Mode() == b.Mode()
}
