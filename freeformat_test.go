// Copyright 2017 The go-mp3 Authors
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
	"bytes"
	"encoding/binary"
	"io"
	"os"
	"testing"

	"github.com/hajimehoshi/go-mp3/internal/frameheader"
	"github.com/hajimehoshi/go-mp3/internal/sideinfo"
	"github.com/hajimehoshi/go-mp3/task_support/taskcheck"
)

// rawFrame is one verbatim MP3 frame taken from a shipped fixture.
type rawFrame struct {
	data []byte
	h    frameheader.FrameHeader
	size int
	pad  int
	crc  bool
}

// allFrames walks a whole fixture file and returns every Layer-III frame in
// order, locating each with the same header rules the decoder uses. No
// external codec is involved.
func allFrames(t *testing.T, name string) []rawFrame {
	t.Helper()
	raw, err := os.ReadFile("example/" + name + ".mp3")
	if err != nil {
		t.Fatal(err)
	}
	var frames []rawFrame
	for p := 0; p+4 <= len(raw); {
		h := frameheader.FrameHeader(binary.BigEndian.Uint32(raw[p : p+4]))
		if !h.IsValid() || h.Layer() != 1 || h.BitrateIndex() == 0 {
			p++
			continue
		}
		size, err := h.FrameSize()
		if err != nil || size < 4 || p+size > len(raw) {
			p++
			continue
		}
		frames = append(frames, rawFrame{
			data: append([]byte(nil), raw[p:p+size]...),
			h:    h,
			size: size,
			pad:  int(h.PaddingBit()),
			crc:  h.ProtectionBit() == 0,
		})
		p += size
	}
	return frames
}

// selectWindow returns want consecutive frames sharing one constant
// padding-free base length. requireMixed additionally demands at least one
// padded and one unpadded frame. A shipped file can change bitrate or be
// uniformly padded near the start, so a suitable window is located explicitly
// rather than assumed.
func selectWindow(t *testing.T, name string, want int, requireMixed bool) []rawFrame {
	t.Helper()
	all := allFrames(t, name)
	for i := 0; i+want <= len(all); i++ {
		base := all[i].size - all[i].pad
		ok, padded, unpadded := true, 0, 0
		for j := i; j < i+want; j++ {
			if all[j].size-all[j].pad != base {
				ok = false
				break
			}
			if all[j].pad == 1 {
				padded++
			} else {
				unpadded++
			}
		}
		if !ok || (requireMixed && (padded == 0 || unpadded == 0)) {
			continue
		}
		out := make([]rawFrame, want)
		copy(out, all[i:i+want])
		return out
	}
	t.Fatalf("%s: no %d-frame window (mixed=%v)", name, want, requireMixed)
	return nil
}

// parseFrames returns a stable window of want same-base frames.
func parseFrames(t *testing.T, name string, want int) []rawFrame {
	return selectWindow(t, name, want, false)
}

// parseFramesMixed returns a same-base window containing both padding states.
func parseFramesMixed(t *testing.T, name string, want int) []rawFrame {
	return selectWindow(t, name, want, true)
}

// frameOffsets returns the stream offset of each frame header.
func frameOffsets(frames []rawFrame) []int {
	offsets := make([]int, len(frames))
	pos := 0
	for i, f := range frames {
		offsets[i] = pos
		pos += f.size
	}
	return offsets
}

// buildCRCStream constructs, in pure Go, a free-format stream whose final
// frame is CRC protected. The shipped fixtures carry no real CRC frame
// (protection-bit-0 words in them are incidental payload syncs), so the CRC
// frame is synthesized from a normal last frame:
//
//   - the header's protection bit is cleared and two CRC bytes are inserted;
//   - the side-info and every main-data byte the Huffman decoder can reach
//     are kept;
//   - two provably-ancillary tail bytes (never read by Huffman decoding) are
//     removed, so the frame keeps its exact original length and base size.
//
// The returned stream therefore decodes to the same PCM as the verbatim
// reference while exercising the decoder's CRC header interpretation.
func buildCRCStream(t *testing.T, frames []rawFrame) (stream []byte, offsets []int, crcFrame int) {
	t.Helper()
	orig := concatFrames(frames)
	origOffsets := frameOffsets(frames)
	unusedOff, _, mainEnd := lastFrameUnusedTail(t, orig, frames, origOffsets)
	if mainEnd-unusedOff < 2 {
		t.Fatalf("last frame has only %d ancillary bytes, need 2", mainEnd-unusedOff)
	}

	last := len(frames) - 1
	for i, f := range frames {
		if i != last {
			stream = append(stream, f.data...)
			continue
		}
		hdr := append([]byte(nil), f.data[:4]...)
		// The protection bit is header bit 16, i.e. the LSB of byte 1.
		hdr[1] &^= 0x01
		siSize := f.h.SideInfoSize()
		si := f.data[4 : 4+siSize]
		// Drop the final two never-read ancillary bytes to make room for CRC.
		mainData := f.data[4+siSize : len(f.data)-2]
		crc := []byte{0xAB, 0xCD}
		frame := append([]byte{}, hdr...)
		frame = append(frame, crc...)
		frame = append(frame, si...)
		frame = append(frame, mainData...)
		if len(frame) != f.size {
			t.Fatalf("CRC frame length %d != original %d", len(frame), f.size)
		}
		stream = append(stream, frame...)
	}

	offsets = frameOffsets(frames)
	for _, off := range offsets {
		stream[off+2] &= 0x0f // free-format bitrate index; other header bits stay
	}
	return stream, offsets, last
}

// buildFreeStream concatenates frames and flips every header's bitrate index
// to 0 (free-format); all other bytes, including CRC words and payloads, are
// left untouched. The returned offsets point at each frame header.
func buildFreeStream(frames []rawFrame) (stream []byte, offsets []int) {
	for _, f := range frames {
		offsets = append(offsets, len(stream))
		stream = append(stream, f.data...)
	}
	for _, off := range offsets {
		stream[off+2] &= 0x0f
	}
	return stream, offsets
}

// concatFrames returns the same frames with their original headers, i.e. the
// ordinary bitrate-table reference stream.
func concatFrames(frames []rawFrame) []byte {
	var out []byte
	for _, f := range frames {
		out = append(out, f.data...)
	}
	return out
}

// sumSizes is the total encoded length of the frames.
func sumSizes(frames []rawFrame) int {
	n := 0
	for _, f := range frames {
		n += f.size
	}
	return n
}

// buildID3v2 wraps payload in an ID3v2.3 tag using a syncsafe length, matching
// what source.skipTags understands.
func buildID3v2(payload []byte) []byte {
	n := len(payload)
	tag := []byte{'I', 'D', '3', 0x03, 0x00, 0x00}
	tag = append(tag,
		byte((n>>21)&0x7f), byte((n>>14)&0x7f),
		byte((n>>7)&0x7f), byte(n&0x7f))
	return append(tag, payload...)
}

func decodeAll(t *testing.T, stream []byte) ([]byte, *Decoder) {
	t.Helper()
	d, err := NewDecoder(bytes.NewReader(stream))
	if err != nil {
		t.Fatal(err)
	}
	pcm, err := io.ReadAll(d)
	if err != nil {
		t.Fatal(err)
	}
	return pcm, d
}

// sideInfoReader feeds a single byte slice to sideinfo.Read.
type sideInfoReader struct{ b []byte }

func (r *sideInfoReader) ReadFull(p []byte) (int, error) {
	n := copy(p, r.b)
	r.b = r.b[n:]
	return n, nil
}

// lastFrameUnusedTail returns the absolute offset (within stream) of the
// first main-data byte that the final frame's scalefactor/Huffman decoding
// never reads, plus the frame's main-data region bounds. Anything at or after
// unusedOff is ancillary data: it cannot change the decoded PCM.
func lastFrameUnusedTail(t *testing.T, stream []byte, frames []rawFrame, offsets []int) (unusedOff, mainOff, mainEnd int) {
	t.Helper()
	last := len(frames) - 1
	off := offsets[last]
	fr := frames[last]
	h := fr.h
	siOff := off + 4
	if fr.crc {
		siOff += 2
	}
	siSize := h.SideInfoSize()
	si, err := sideinfo.Read(&sideInfoReader{b: append([]byte(nil), stream[siOff:siOff+siSize]...)}, h, fr.size)
	if err != nil {
		t.Fatal(err)
	}
	mainSize := fr.size - 4 - siSize
	if fr.crc {
		mainSize -= 2
	}
	mainOff = siOff + siSize
	mainEnd = mainOff + mainSize

	totalBits := 0
	for gr := 0; gr < h.Granules(); gr++ {
		for ch := 0; ch < h.NumberOfChannels(); ch++ {
			totalBits += si.Part2_3Length[gr][ch]
		}
	}
	consumedBytes := (totalBits + 7) / 8
	// main_data_begin bytes come from earlier frames; the remainder is read
	// out of this frame's own main data.
	consumedOwn := consumedBytes - si.MainDataBegin
	if consumedOwn < 0 {
		consumedOwn = 0
	}
	return mainOff + consumedOwn, mainOff, mainEnd
}

// TestFreeFormatPCM verifies that a free-format stream decodes to exactly the
// same 16-bit little-endian stereo PCM as the original bitrate-table stream.
func TestFreeFormatPCM(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		for _, tc := range []struct {
			name       string
			wantRate   int
			frameCount int
		}{
			{"classic", 44100, 12},
			{"mpeg2", 22050, 12},
		} {
			frames := parseFrames(t, tc.name, tc.frameCount)
			c.Check(len(frames) == tc.frameCount,
				"%s: collected %d frames, want %d", tc.name, len(frames), tc.frameCount)
			if len(frames) != tc.frameCount {
				continue
			}

			refPCM, refDec := decodeAll(t, concatFrames(frames))
			free, offsets := buildFreeStream(frames)

			// The construction really did clear every bitrate index.
			allFree := true
			for _, off := range offsets {
				h := frameheader.FrameHeader(binary.BigEndian.Uint32(free[off : off+4]))
				if h.BitrateIndex() != 0 {
					allFree = false
				}
			}
			c.Check(allFree, "%s: not every header is free-format", tc.name)

			gotPCM, gotDec := decodeAll(t, free)
			c.Check(gotDec.SampleRate() == tc.wantRate,
				"%s: sample rate = %d, want %d", tc.name, gotDec.SampleRate(), tc.wantRate)
			c.Check(refDec.SampleRate() == gotDec.SampleRate(),
				"%s: sample rate changed under free format", tc.name)

			wantPCMLen := tc.frameCount * int(frames[0].h.BytesPerFrame())
			c.Check(len(gotPCM) == wantPCMLen,
				"%s: PCM length = %d, want %d", tc.name, len(gotPCM), wantPCMLen)
			c.Check(len(gotPCM) == len(refPCM),
				"%s: free PCM length %d differs from reference %d", tc.name, len(gotPCM), len(refPCM))
			c.Check(bytes.Equal(gotPCM, refPCM),
				"%s: free-format PCM is not byte-identical to the reference", tc.name)

			// Guard against a vacuous all-zero comparison.
			zero := make([]byte, len(refPCM))
			c.Check(!bytes.Equal(refPCM, zero),
				"%s: reference PCM is all zeros", tc.name)
		}
	})
}

// TestFreeFormatFraming exercises frame-length discovery and the boundaries
// of the decoded audio: decoy headers in payloads, mixed padding, CRC words,
// truncated tail frames, the three-header lock and the seekable Length.
func TestFreeFormatFraming(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// --- Decoy sync word inside the last frame's ancillary data. ---
		for _, name := range []string{"classic", "mpeg2"} {
			frames := parseFrames(t, name, 12)
			c.Check(len(frames) == 12, "%s: collected %d frames", name, len(frames))
			if len(frames) != 12 {
				continue
			}
			refPCM, _ := decodeAll(t, concatFrames(frames))
			stream, offsets := buildFreeStream(frames)

			unusedOff, mainOff, mainEnd := lastFrameUnusedTail(t, stream, frames, offsets)
			// Proof: four whole decoy bytes fit past the last consumed
			// Huffman/scalefactor byte but inside the main data.
			c.Check(unusedOff+4 <= mainEnd && unusedOff >= mainOff,
				"%s: no safe ancillary slot: off=%d range=[%d,%d)", name, unusedOff, mainOff, mainEnd)

			// Plant a fully valid free-format header word (a copy of the
			// real header) where main-data sync words are allowed to occur.
			lastOff := offsets[len(offsets)-1]
			decoy := append([]byte(nil), stream[lastOff:lastOff+4]...)
			decoyH := frameheader.FrameHeader(binary.BigEndian.Uint32(decoy))
			c.Check(decoyH.IsValid() && decoyH.BitrateIndex() == 0 && decoyH.Layer() == 1,
				"%s: planted decoy is not a valid free frame header", name)
			copy(stream[unusedOff:unusedOff+4], decoy)
			c.Check(binary.BigEndian.Uint32(stream[unusedOff:unusedOff+4]) ==
				binary.BigEndian.Uint32(decoy), "%s: decoy not written", name)

			gotPCM, d := decodeAll(t, stream)
			c.Check(bytes.Equal(gotPCM, refPCM),
				"%s: payload decoy header changed the PCM (it touched Huffman bits)", name)
			c.Check(len(d.frameStarts) == 12,
				"%s: decoy created a phantom frame: %d starts", name, len(d.frameStarts))
		}

		// --- Varying per-frame padding with a constant base length. ---
		for _, name := range []string{"classic", "mpeg2"} {
			frames := parseFramesMixed(t, name, 12)
			padded, unpadded := 0, 0
			for _, f := range frames {
				if f.pad == 1 {
					padded++
				} else {
					unpadded++
				}
			}
			c.Check(padded > 0 && unpadded > 0,
				"%s: fixture does not mix padding (pad=%d unpad=%d)", name, padded, unpadded)

			stream, _ := buildFreeStream(frames)
			refPCM, _ := decodeAll(t, concatFrames(frames))
			gotPCM, d := decodeAll(t, stream)
			c.Check(bytes.Equal(gotPCM, refPCM), "%s: mixed padding changed PCM", name)

			// The recorded frame starts must follow base + each frame's pad.
			base := frames[0].size - frames[0].pad
			spacingOK := len(d.frameStarts) == len(frames)
			for i := 1; i < len(frames) && spacingOK; i++ {
				want := int64(base + frames[i-1].pad)
				if d.frameStarts[i]-d.frameStarts[i-1] != want {
					spacingOK = false
				}
			}
			c.Check(spacingOK, "%s: frame starts ignore per-frame padding", name)
		}

		// --- A Go-synthesized CRC frame keeps its two CRC bytes. ---
		{
			frames := parseFrames(t, "classic", 10)
			stream, offsets, crcFrame := buildCRCStream(t, frames)

			crcH := frameheader.FrameHeader(binary.BigEndian.Uint32(stream[offsets[crcFrame] : offsets[crcFrame]+4]))
			c.Check(crcH.ProtectionBit() == 0, "synthesized frame protection bit was not cleared")
			c.Check(crcH.BitrateIndex() == 0, "synthesized CRC frame is not free-format")
			// The two CRC bytes sit directly after the header and survive.
			c.Check(stream[offsets[crcFrame]+4] == 0xAB && stream[offsets[crcFrame]+5] == 0xCD,
				"CRC bytes not located right after the header")
			// The frame kept its original length (base size unchanged).
			c.Check(len(stream) == sumSizes(frames),
				"CRC construction changed the total stream length")

			refPCM, _ := decodeAll(t, concatFrames(frames))
			gotPCM, _ := decodeAll(t, stream)
			c.Check(bytes.Equal(gotPCM, refPCM),
				"CRC frame decoded differently: a Huffman-read byte was touched")
		}

		// --- A truncated final frame yields no PCM for that frame. ---
		for _, name := range []string{"classic", "mpeg2"} {
			frames := parseFrames(t, name, 14)
			c.Check(len(frames) >= 13, "%s: collected %d frames for truncation", name, len(frames))
			if len(frames) < 13 {
				continue
			}
			complete := frames[:12]
			stream, _ := buildFreeStream(frames[:13])
			// Cut the thirteenth frame down to a partial tail.
			fullLen := len(stream)
			cut := fullLen - len(frames[12].data)/2
			truncated := stream[:cut]

			refPCM, _ := decodeAll(t, concatFrames(complete))
			gotPCM, d := decodeAll(t, truncated)
			c.Check(bytes.Equal(gotPCM, refPCM),
				"%s: truncated tail changed or dropped complete-frame PCM", name)
			c.Check(len(d.frameStarts) == 12,
				"%s: Length scan counted the truncated frame: %d", name, len(d.frameStarts))

			// Length counts only the complete frames' PCM.
			c.Check(d.Length() == int64(len(refPCM)),
				"%s: Length = %d, want %d", name, d.Length(), len(refPCM))

			// The same EOF rule must hold for a non-seekable source fed one
			// byte at a time: complete frames decode, the partial tail does not.
			nd, err := NewDecoder(&chunkReader{b: append([]byte(nil), truncated...), max: 1, zero: true})
			c.Check(err == nil, "%s: non-seekable truncated NewDecoder: %v", name, err)
			if err == nil {
				c.Check(nd.Length() == -1, "%s: non-seekable Length must be -1", name)
				streamPCM, rerr := io.ReadAll(nd)
				c.Check(rerr == nil, "%s: non-seekable truncated read: %v", name, rerr)
				c.Check(bytes.Equal(streamPCM, refPCM),
					"%s: non-seekable truncated PCM differs", name)
			}
		}

		// --- Fewer than three headers cannot lock the framing. ---
		for _, n := range []int{1, 2} {
			frames := parseFrames(t, "classic", n)
			stream, _ := buildFreeStream(frames)
			d, err := NewDecoder(bytes.NewReader(stream))
			c.Check(err != nil && d == nil,
				"stream with %d free header(s) must fail to lock, got err=%v", n, err)
		}

		// --- A valid free header in leading non-frame data is rejected. ---
		{
			frames := parseFrames(t, "classic", 12)
			real, _ := buildFreeStream(frames)
			// A 32-byte lead whose first word is a valid, compatible free
			// header (padding cleared) but which is not a real frame: its
			// distance to the next real header (32 bytes) is below the 64
			// byte minimum, so it cannot satisfy the three-header rule.
			lead := make([]byte, 32)
			first := binary.BigEndian.Uint32(real[:4]) &^ uint32(1<<9) // padding bit off
			binary.BigEndian.PutUint32(lead[:4], first)
			withLead := append(lead, real...)

			decH := frameheader.FrameHeader(first)
			c.Check(decH.IsValid() && decH.BitrateIndex() == 0, "leading decoy is not a valid free header")
			refPCM, _ := decodeAll(t, concatFrames(frames))
			gotPCM, d := decodeAll(t, withLead)
			c.Check(d.freeBaseSize == frames[0].size-frames[0].pad,
				"lock accepted the leading decoy's wrong frame length")
			c.Check(len(d.frameStarts) == len(frames),
				"leading decoy created a phantom frame: %d starts", len(d.frameStarts))
			c.Check(bytes.Equal(gotPCM, refPCM),
				"leading non-frame data changed the decoded PCM")
		}

		// --- An ID3v2 tag before the stream keeps positions absolute. ---
		{
			frames := parseFrames(t, "classic", 12)
			stream, _ := buildFreeStream(frames)
			// Build an ID3v2.3 tag; its payload even contains a fake free
			// header word, which must be skipped as ordinary tag bytes.
			payload := make([]byte, 128)
			binary.BigEndian.PutUint32(payload[10:14], binary.BigEndian.Uint32(stream[:4]))
			tag := buildID3v2(payload)
			tagged := append(tag, stream...)

			refPCM, _ := decodeAll(t, concatFrames(frames))
			gotPCM, d := decodeAll(t, tagged)
			c.Check(bytes.Equal(gotPCM, refPCM), "ID3-tagged free stream PCM differs")
			c.Check(d.Length() == int64(len(refPCM)),
				"ID3-tagged Length = %d, want %d", d.Length(), len(refPCM))
			c.Check(len(d.frameStarts) == len(frames),
				"ID3 tag produced %d frame starts, want %d", len(d.frameStarts), len(frames))
		}

		// --- Seek back to 0 re-reads the whole stream identically. ---
		{
			frames := parseFrames(t, "classic", 12)
			stream, _ := buildFreeStream(frames)
			refPCM, d := decodeAll(t, stream)
			off, err := d.Seek(0, io.SeekStart)
			c.Check(err == nil && off == 0, "Seek(0,Start) = %d, %v", off, err)
			reread, err := io.ReadAll(d)
			c.Check(err == nil, "re-read after seek: %v", err)
			c.Check(bytes.Equal(reread, refPCM), "PCM after Seek(0) differs")
		}
	})
}

// chunkReader hands out at most max bytes per Read and never implements
// io.Seeker, so it exercises the streaming (non-seekable) path.
type chunkReader struct {
	b      []byte
	max    int
	zero   bool
	reads  int
	pulled int
}

func (r *chunkReader) Read(p []byte) (int, error) {
	if len(r.b) == 0 {
		return 0, io.EOF
	}
	if r.zero && r.reads%3 == 0 {
		r.reads++
		return 0, nil // legal zero-count read, must be tolerated
	}
	r.reads++
	n := r.max
	if n > len(p) {
		n = len(p)
	}
	if n > len(r.b) {
		n = len(r.b)
	}
	copy(p, r.b[:n])
	r.pulled += n
	r.b = r.b[n:]
	return n, nil
}

// TestFreeFormatSources checks that source delivery style never changes the
// PCM: one-byte readers, odd chunk sizes, non-seekable readers, bounded
// look-ahead and two independently interleaved decoders.
func TestFreeFormatSources(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		frames := parseFrames(t, "classic", 12)
		c.Check(len(frames) == 12, "collected %d frames", len(frames))
		if len(frames) != 12 {
			return
		}
		stream, _ := buildFreeStream(frames)
		refPCM, seekDec := decodeAll(t, stream)

		// Various non-seekable chunkings, including one byte at a time,
		// must all produce the identical PCM and report Length == -1.
		for _, chunk := range []int{1, 2, 3, 7, 64} {
			r := &chunkReader{b: append([]byte(nil), stream...), max: chunk, zero: chunk == 1}
			d, err := NewDecoder(r)
			c.Check(err == nil, "chunk=%d NewDecoder: %v", chunk, err)
			if err != nil {
				continue
			}
			c.Check(d.Length() == -1, "chunk=%d: non-seekable Length = %d, want -1", chunk, d.Length())
			got, err := io.ReadAll(d)
			c.Check(err == nil, "chunk=%d read: %v", chunk, err)
			c.Check(bytes.Equal(got, refPCM), "chunk=%d: PCM differs from seekable reference", chunk)
		}
		c.Check(seekDec.Length() == int64(len(refPCM)),
			"seekable Length = %d, want %d", seekDec.Length(), len(refPCM))

		// The decoder must not pull the whole file before emitting the
		// first PCM: the recognition buffer is bounded to 8192 bytes.
		{
			r := &chunkReader{b: append([]byte(nil), stream...), max: 1}
			d, err := NewDecoder(r)
			c.Check(err == nil, "bounded-buffer NewDecoder: %v", err)
			if err == nil {
				first := make([]byte, 4)
				n, err := io.ReadFull(d, first)
				c.Check(err == nil && n == 4, "first PCM read: n=%d err=%v", n, err)
				c.Check(r.pulled <= freeFormatLookahead,
					"underlying reader pulled %d bytes before first PCM; cap is %d",
					r.pulled, freeFormatLookahead)
			}
		}

		// Two decoder instances keep independent state while interleaved.
		{
			d1, err := NewDecoder(bytes.NewReader(append([]byte(nil), stream...)))
			c.Check(err == nil, "interleaved d1: %v", err)
			d2, err := NewDecoder(bytes.NewReader(append([]byte(nil), stream...)))
			c.Check(err == nil, "interleaved d2: %v", err)
			var out1, out2 []byte
			tmp := make([]byte, 11)
			for {
				n1, e1 := d1.Read(tmp)
				out1 = append(out1, tmp[:n1]...)
				n2, e2 := d2.Read(tmp)
				out2 = append(out2, tmp[:n2]...)
				if e1 == io.EOF && e2 == io.EOF {
					break
				}
				c.Check(e1 == nil || e1 == io.EOF, "d1 interleaved read: %v", e1)
				c.Check(e2 == nil || e2 == io.EOF, "d2 interleaved read: %v", e2)
			}
			c.Check(bytes.Equal(out1, refPCM), "interleaved d1 PCM differs")
			c.Check(bytes.Equal(out2, refPCM), "interleaved d2 PCM differs")
		}
	})
}
