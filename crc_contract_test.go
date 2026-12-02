// mpa, an MPEG-1 Audio library
// Copyright (C) 2014 KORÁNDI Zoltán <korandi.z@gmail.com>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License, version 3 as
// published by the Free Software Foundation.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.

package mpa

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"math"
	"strconv"
	"testing"
)

// ---------------------------------------------------------------------------
// Minimal MSB-first bit writer used to construct contract frames.
// ---------------------------------------------------------------------------

type crcBitWriter struct {
	buf  bytes.Buffer
	cur  byte
	n    int // number of bits accumulated in cur (0..7)
	bits int // total number of bits written
}

// write writes the low n bits of v, most significant bit first.
func (w *crcBitWriter) write(v uint64, n int) {
	for i := n - 1; i >= 0; i-- {
		w.cur = w.cur<<1 | byte((v>>uint(i))&1)
		w.n++
		w.bits++
		if w.n == 8 {
			w.buf.WriteByte(w.cur)
			w.cur = 0
			w.n = 0
		}
	}
}

// bytes flushes any partial byte (zero-padded in its low bits) and returns
// the written bytes.
func (w *crcBitWriter) bytes() []byte {
	if w.n > 0 {
		w.buf.WriteByte(w.cur << uint(8-w.n))
		w.cur = 0
		w.n = 0
	}
	return w.buf.Bytes()
}

// bitOffset returns the absolute bit offset of the next write relative to the
// start of the audio body, which begins after the 4-byte header and the
// 2-byte CRC field (frame bit offset 48).
func (w *crcBitWriter) absBit() int { return 48 + w.bits }

// ---------------------------------------------------------------------------
// Independent CRC reference.
//
// This is deliberately a separate, table-driven implementation from the
// production crc16 accumulator: init 0xffff, polynomial 0x8005, MSB-first,
// no final XOR. It consumes arbitrary bit ranges of a finished frame, so it
// can express exactly which bits the contract says are protected.
// ---------------------------------------------------------------------------

func refCRC16Bits(bits []byte) uint16 {
	var table [256]uint16
	for i := 0; i < 256; i++ {
		c := uint16(i) << 8
		for j := 0; j < 8; j++ {
			if c&0x8000 != 0 {
				c = (c << 1) ^ 0x8005
			} else {
				c <<= 1
			}
		}
		table[i] = c
	}

	crc := uint16(0xffff)
	fullBytes := len(bits) / 8
	for i := 0; i < fullBytes; i++ {
		var b byte
		for j := 0; j < 8; j++ {
			b = b<<1 | bits[8*i+j]
		}
		crc = crc<<8 ^ table[byte(crc>>8)^b]
	}
	for i := 8 * fullBytes; i < len(bits); i++ {
		crc ^= uint16(bits[i]) << 15
		if crc&0x8000 != 0 {
			crc = (crc << 1) ^ 0x8005
		} else {
			crc <<= 1
		}
	}
	return crc
}

// refCRC16Ranges computes the reference CRC over the given absolute bit
// ranges of frame, concatenated in order.
func refCRC16Ranges(frame []byte, ranges ...[2]int) uint16 {
	bits := make([]byte, 0)
	for _, r := range ranges {
		for i := r[0]; i < r[1]; i++ {
			bits = append(bits, (frame[i/8]>>uint(7-i%8))&1)
		}
	}
	return refCRC16Bits(bits)
}

// ---------------------------------------------------------------------------
// Frame generator.
// ---------------------------------------------------------------------------

type crcVariant struct {
	name  string
	layer int // 1 or 2
	mode  int // ModeMono / ModeStereo / ModeJointStereo
	ext   int // mode_extension for ModeJointStereo
	brIdx int
	sfIdx int
}

func (v crcVariant) nChannels() int {
	if v.mode == ModeMono {
		return 1
	}
	return 2
}

func (v crcVariant) bound() int {
	if v.mode == ModeJointStereo {
		return 4 * (v.ext + 1)
	}
	return 32
}

// crcFrame is a generated frame plus the locations of its syntax regions.
type crcFrame struct {
	data []byte
	crc  uint16
	v    crcVariant
	seed int

	hdrProtected [2]int // last 16 header bits: frame bits [16,32)
	crcField     [2]int // crc_check word: frame bits [32,48)
	allocRange   [2]int // encoded bit allocation fields
	scfsiRange   [2]int // Layer II SCFSI fields (zero range for Layer I)
	sfRange      [2]int // scalefactor fields
	sampleRange  [2]int // quantized sample codes
	ancByte      int    // first byte of the trailing ancillary/padding area
}

// crcHeader builds the raw 32-bit header using the same field shifts the
// decoder parses (MPEG-1 Audio header layout).
func crcHeader(v crcVariant, padding int) uint32 {
	layerField := uint32(4 - v.layer) // 3 for Layer I, 2 for Layer II
	h := uint32(0xfff)<<20 |          // syncword
		1<<19 | // ID (MPEG-1)
		layerField<<17 | // layer
		0<<16 | // protection_bit == 0: crc_check present
		uint32(v.brIdx)<<12 |
		uint32(v.sfIdx)<<10 |
		uint32(padding)<<9 |
		0<<8 | // private bit
		uint32(v.mode)<<6 |
		uint32(v.ext)<<4 |
		0<<3 | // copyright
		0<<2 | // original
		0 // emphasis
	return h
}

// crcSampleCode returns a deterministic, non-zero w-bit sample code.
func crcSampleCode(w, seed int) uint64 {
	if w <= 0 {
		return 0
	}
	mask := uint64(1)<<uint(w) - 1
	c := uint64(seed+1)*0x9e3779b97f4a7c15 + uint64(w)*0xbf58476d1ce4e5b9
	c &= mask
	if c == 0 {
		c = 1
	}
	return c
}

// pickL2AllocIndex chooses an allocation-table index whose decoded value is a
// small positive sample width, or a grouped code as a fallback.
func pickL2AllocIndex(row aTabRow) int {
	limit := 1 << uint(row.nbal)
	for _, want := range []int8{3, 4, 2, 5, 6} {
		for i := 0; i < limit; i++ {
			if row.bits[i] == want {
				return i
			}
		}
	}
	for i := 1; i < limit; i++ {
		if row.bits[i] != 0 {
			return i
		}
	}
	return 0
}

// buildCRCFrame generates one complete, CRC-protected, non-zero frame. It
// writes the syntax fields in exactly the order the production decoder reads
// them, including the joint-stereo bound handling and the duplicated
// allocation of shared subbands.
func buildCRCFrame(t *testing.T, v crcVariant, seed int, fakeSync bool) *crcFrame {
	t.Helper()

	h := crcHeader(v, 0)
	valid, frameSize := validateHeader(h)
	if !valid || frameSize == 0 {
		t.Fatalf("%s: unsupported generator header (valid=%v size=%d)", v.name, valid, frameSize)
	}

	bw := &crcBitWriter{}
	f := &crcFrame{v: v, seed: seed, data: make([]byte, frameSize),
		hdrProtected: [2]int{16, 32}, crcField: [2]int{32, 48}}

	alloc := [2][32]int{}

	if v.layer == 1 {
		// ---- bit allocation (4 bits per encoded field) ----
		f.allocRange[0] = bw.absBit()
		for sb := 0; sb < 32; sb++ {
			nch := v.nChannels()
			if sb >= v.bound() {
				nch = 1
			}
			for ch := 0; ch < nch; ch++ {
				raw := 1 + (sb+seed)%3 // raw codes 1..3 -> widths 2..4
				bw.write(uint64(raw), 4)
				alloc[ch][sb] = raw + 1 // decoder maps raw>0 to raw+1
			}
		}
		for sb := v.bound(); sb < 32; sb++ {
			alloc[1][sb] = alloc[0][sb]
		}
		f.allocRange[1] = bw.absBit()

		// ---- scalefactors (not CRC-covered) ----
		f.sfRange[0] = bw.absBit()
		for sb := 0; sb < 32; sb++ {
			for ch := 0; ch < v.nChannels(); ch++ {
				if alloc[ch][sb] != 0 {
					bw.write(3, 6) // scalefactor index 3 -> 1.0
				}
			}
		}
		f.sfRange[1] = bw.absBit()

		// ---- quantized samples (not CRC-covered) ----
		f.sampleRange[0] = bw.absBit()
		for s := 0; s < 12; s++ {
			for sb := 0; sb < 32; sb++ {
				nch := v.nChannels()
				if sb >= v.bound() {
					nch = 1
				}
				for ch := 0; ch < nch; ch++ {
					w := alloc[ch][sb]
					if w != 0 {
						bw.write(crcSampleCode(w, seed*100+s*32+sb*2+ch), w)
					}
				}
			}
		}
		f.sampleRange[1] = bw.absBit()
	} else {
		// ---- Layer II allocation, using the same table as decode path ----
		tabIdx := v.nChannels() - 1 // 0 for mono, 1 for stereo/joint
		aTab := allocationTables[tabIdx][v.sfIdx][v.brIdx]
		if aTab == nil {
			t.Fatalf("%s: no allocation table for sf=%d br=%d", v.name, v.sfIdx, v.brIdx)
		}

		f.allocRange[0] = bw.absBit()
		idx := [2][32]int{}
		for sb := 0; sb < 32; sb++ {
			nch := v.nChannels()
			if sb >= v.bound() {
				nch = 1
			}
			row := aTab[sb]
			for ch := 0; ch < nch; ch++ {
				i := pickL2AllocIndex(row)
				idx[ch][sb] = i
				bw.write(uint64(i), row.nbal)
				alloc[ch][sb] = int(row.bits[i])
			}
		}
		for sb := v.bound(); sb < 32; sb++ {
			alloc[1][sb] = alloc[0][sb]
			idx[1][sb] = idx[0][sb]
		}
		f.allocRange[1] = bw.absBit()

		// ---- SCFSI (2 bits per channel field actually present) ----
		f.scfsiRange[0] = bw.absBit()
		const scfsi = 1 // two scalefactors per allocated channel-subband
		for sb := 0; sb < 32; sb++ {
			for ch := 0; ch < v.nChannels(); ch++ {
				if alloc[ch][sb] != 0 {
					bw.write(scfsi, 2)
				}
			}
		}
		f.scfsiRange[1] = bw.absBit()

		// ---- scalefactors: scfsi == 1 means two 6-bit fields ----
		f.sfRange[0] = bw.absBit()
		for sb := 0; sb < 32; sb++ {
			for ch := 0; ch < v.nChannels(); ch++ {
				if alloc[ch][sb] != 0 {
					bw.write(3, 6) // first scalefactor
					bw.write(3, 6) // second scalefactor (scfsi 1 reuses/reads third)
				}
			}
		}
		f.sfRange[1] = bw.absBit()

		// ---- quantized samples ----
		f.sampleRange[0] = bw.absBit()
		for gr := 0; gr < 12; gr++ {
			for sb := 0; sb < 32; sb++ {
				nch := v.nChannels()
				if sb >= v.bound() {
					nch = 1
				}
				for ch := 0; ch < nch; ch++ {
					a := alloc[ch][sb]
					if a > 0 {
						for s := 0; s < 3; s++ {
							w := a
							bw.write(crcSampleCode(w, seed*1000+gr*128+sb*4+s*2+ch), w)
						}
					} else if a < 0 {
						w := -a // width of the grouped triplet code
						bw.write(crcSampleCode(w, seed*1000+gr*128+sb*4+ch), w)
					}
				}
			}
		}
		f.sampleRange[1] = bw.absBit()
	}

	body := bw.bytes()
	copy(f.data[0:4], []byte{byte(h >> 24), byte(h >> 16), byte(h >> 8), byte(h)})
	copy(f.data[6:], body)
	f.ancByte = 6 + len(body)

	// The reference CRC covers the last 16 header bits plus allocation and
	// SCFSI, exactly as specified; the CRC field itself is skipped.
	f.crc = refCRC16Ranges(f.data, f.hdrProtected, f.allocRange, f.scfsiRange)
	binary.BigEndian.PutUint16(f.data[4:6], f.crc)

	if fakeSync {
		// Plant a fake syncword header in the ancillary tail. It must never
		// be mistaken for the next frame.
		if f.ancByte+4 > frameSize {
			t.Fatalf("%s: no room for fake sync in ancillary (ancByte=%d size=%d)", v.name, f.ancByte, frameSize)
		}
		fs := []byte{0xff, 0xfe, 0x40, 0xc0}
		copy(f.data[f.ancByte:f.ancByte+4], fs)
	}

	return f
}

// crcMutateFrame returns a copy of f with the given mutation applied.
func crcMutateFrame(f *crcFrame, mut func([]byte)) []byte {
	out := make([]byte, len(f.data))
	copy(out, f.data)
	mut(out)
	return out
}

func crcFlipBit(data []byte, bit int) {
	data[bit/8] ^= 1 << uint(7-bit%8)
}

// ---------------------------------------------------------------------------
// Chunked input reader with configurable Read sizes.
// ---------------------------------------------------------------------------

type crcChunkReader struct {
	data []byte
	pos  int
	size int // maximum bytes returned per Read; 0 means unlimited
	rot  []int
	ri   int
}

func newCRCChunkReader(data []byte, chunk int) *crcChunkReader {
	return &crcChunkReader{data: data, size: chunk}
}

func newCRCRotatingChunkReader(data []byte) *crcChunkReader {
	return &crcChunkReader{data: data, rot: []int{1, 2, 3, 5, 8, 13, 64}}
}

func (r *crcChunkReader) Read(p []byte) (int, error) {
	if r.pos >= len(r.data) {
		return 0, io.EOF
	}
	n := len(p)
	if len(r.rot) > 0 {
		if cs := r.rot[r.ri%len(r.rot)]; cs > 0 && n > cs {
			n = cs
		}
		r.ri++
	} else if r.size > 0 && n > r.size {
		n = r.size
	}
	if rem := len(r.data) - r.pos; n > rem {
		n = rem
	}
	copy(p, r.data[r.pos:r.pos+n])
	r.pos += n
	return n, nil
}

// ---------------------------------------------------------------------------
// PCM collection and comparison.
// ---------------------------------------------------------------------------

type crcPCMFrame struct {
	n  int
	ch [2][]float32
}

func decodeCRCStream(t *testing.T, data []byte, chunk int, check bool) ([]crcPCMFrame, []*CRCError, error) {
	t.Helper()
	d := &Decoder{Input: newCRCChunkReader(data, chunk), CheckCRC: check}
	return collectCRCFrames(t, d)
}

func decodeCRCRotating(t *testing.T, data []byte, check bool) ([]crcPCMFrame, []*CRCError, error) {
	t.Helper()
	d := &Decoder{Input: newCRCRotatingChunkReader(data), CheckCRC: check}
	return collectCRCFrames(t, d)
}

func collectCRCFrames(t *testing.T, d *Decoder) ([]crcPCMFrame, []*CRCError, error) {
	t.Helper()
	var frames []crcPCMFrame
	var crcErrs []*CRCError
	for {
		err := d.DecodeFrame()
		if err != nil {
			var ce *CRCError
			if errors.As(err, &ce) {
				crcErrs = append(crcErrs, ce)
				continue
			}
			if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
				return frames, crcErrs, nil
			}
			return frames, crcErrs, err
		}
		n := d.NSamples()
		fr := crcPCMFrame{n: n}
		for ch := 0; ch < 2; ch++ {
			fr.ch[ch] = make([]float32, n)
			d.ReadSamples(ch, fr.ch[ch])
		}
		frames = append(frames, fr)
	}
}

func assertPCMFramesEqual(t *testing.T, got, want []crcPCMFrame) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("decoded %d frames, want %d", len(got), len(want))
	}
	for i := range want {
		if got[i].n != want[i].n {
			t.Fatalf("frame %d: %d samples/channel, want %d", i, got[i].n, want[i].n)
		}
		for ch := 0; ch < 2; ch++ {
			g, w := got[i].ch[ch], want[i].ch[ch]
			if len(g) != len(w) {
				t.Fatalf("frame %d ch %d: lengths %d vs %d", i, ch, len(g), len(w))
			}
			for s := range w {
				if math.Float32bits(g[s]) != math.Float32bits(w[s]) {
					t.Fatalf("frame %d ch %d sample %d differs: got %v want %v", i, ch, s, g[s], w[s])
				}
			}
		}
	}
}

func assertPCMNonZero(t *testing.T, frames []crcPCMFrame) {
	t.Helper()
	best := float32(0)
	for _, fr := range frames {
		for _, ch := range fr.ch {
			for _, s := range ch {
				a := s
				if a < 0 {
					a = -a
				}
				if a > best {
					best = a
				}
			}
		}
	}
	if best < 0.01 {
		t.Fatalf("generated PCM is effectively silence (max |sample|=%v)", best)
	}
}

// ---------------------------------------------------------------------------
// TestCRCProtectedRegions: verify exactly which bits are covered.
// ---------------------------------------------------------------------------

func TestCRCProtectedRegions(t *testing.T) {
	variants := []crcVariant{
		{name: "L1-mono", layer: 1, mode: ModeMono, brIdx: 14, sfIdx: 1},
		{name: "L1-stereo", layer: 1, mode: ModeStereo, brIdx: 14, sfIdx: 1},
		{name: "L1-joint-stereo", layer: 1, mode: ModeJointStereo, ext: 3, brIdx: 14, sfIdx: 1},
		{name: "L2-mono", layer: 2, mode: ModeMono, brIdx: 10, sfIdx: 2},
		{name: "L2-stereo", layer: 2, mode: ModeStereo, brIdx: 14, sfIdx: 2},
		{name: "L2-joint-stereo", layer: 2, mode: ModeJointStereo, ext: 3, brIdx: 14, sfIdx: 2},
	}

	for _, v := range variants {
		v := v
		t.Run(v.name, func(t *testing.T) {
			f := buildCRCFrame(t, v, 1, false)

			// The independent reference and the stored word must agree.
			if want := refCRC16Ranges(f.data, f.hdrProtected, f.allocRange, f.scfsiRange); want != f.crc {
				t.Fatalf("reference CRC %04x != stored %04x", want, f.crc)
			}

			// Pristine protected frame passes strict checking and yields
			// non-zero PCM.
			frames, crcs, err := decodeCRCStream(t, f.data, 1, true)
			if err != nil {
				t.Fatalf("pristine frame with CheckCRC rejected: %v", err)
			}
			if len(crcs) != 0 {
				t.Fatalf("unexpected CRC errors on pristine frame: %+v", crcs)
			}
			if len(frames) != 1 {
				t.Fatalf("decoded %d frames, want 1", len(frames))
			}
			if d := (&Decoder{Input: bytes.NewReader(f.data), CheckCRC: true}); d.DecodeFrame() != nil {
				t.Fatal("second decode failed")
			} else if d.Layer() != v.layer || d.NChannels() != v.nChannels() {
				t.Fatalf("header mismatch: layer=%d nch=%d", d.Layer(), d.NChannels())
			}
			assertPCMNonZero(t, frames)

			// CheckCRC disabled keeps the legacy behavior and the same PCM.
			legacy, _, err := decodeCRCStream(t, f.data, 1, false)
			if err != nil {
				t.Fatalf("legacy decode failed: %v", err)
			}
			assertPCMFramesEqual(t, frames, legacy)

			// Each mutation case: mutate one region and state whether a
			// CRCError is expected.
			type mutationCase struct {
				name    string
				data    []byte
				wantCRC bool
				// expectedComputed overrides the reference recomputation.
				wantStored uint16
			}

			cases := []mutationCase{
				{
					name:       "protected-header-bit",
					data:       crcMutateFrame(f, func(b []byte) { crcFlipBit(b, 31) }),
					wantCRC:    true,
					wantStored: f.crc,
				},
				{
					name:       "allocation-bit",
					data:       crcMutateFrame(f, func(b []byte) { crcFlipBit(b, f.allocRange[0]) }),
					wantCRC:    true,
					wantStored: f.crc,
				},
				{
					name:       "crc-field-word",
					data:       crcMutateFrame(f, func(b []byte) { crcFlipBit(b, f.crcField[0]) }),
					wantCRC:    true,
					wantStored: f.crc ^ 0x8000, // first bit of the CRC word
				},
				{
					name:    "scalefactor-bit",
					data:    crcMutateFrame(f, func(b []byte) { crcFlipBit(b, f.sfRange[0]) }),
					wantCRC: false,
				},
				{
					name:    "sample-bit",
					data:    crcMutateFrame(f, func(b []byte) { crcFlipBit(b, f.sampleRange[0]) }),
					wantCRC: false,
				},
				{
					name:    "ancillary-byte",
					data:    crcMutateFrame(f, func(b []byte) { b[f.ancByte] ^= 0xa5 }),
					wantCRC: false,
				},
			}
			if v.layer == 2 {
				cases = append(cases, mutationCase{
					name:       "scfsi-bit",
					data:       crcMutateFrame(f, func(b []byte) { crcFlipBit(b, f.scfsiRange[0]) }),
					wantCRC:    true,
					wantStored: f.crc,
				})
			}

			for _, tc := range cases {
				tc := tc
				t.Run(tc.name, func(t *testing.T) {
					d := &Decoder{Input: bytes.NewReader(tc.data), CheckCRC: true}
					err := d.DecodeFrame()

					var ce *CRCError
					isCRC := errors.As(err, &ce)
					if tc.wantCRC {
						if !isCRC {
							t.Fatalf("expected *CRCError, got %v", err)
						}
						if ce.Stored != tc.wantStored {
							t.Errorf("Stored = %04x, want %04x", ce.Stored, tc.wantStored)
						}
						// The production accumulator must equal the
						// independent reference over the mutated protected
						// ranges: this pins the exact coverage.
						wantComputed := refCRC16Ranges(tc.data, f.hdrProtected, f.allocRange, f.scfsiRange)
						if ce.Computed != wantComputed {
							t.Errorf("Computed = %04x, independent reference = %04x", ce.Computed, wantComputed)
						}
						if ce.Computed == ce.Stored && tc.name != "crc-field-word" {
							t.Errorf("mutation did not change the computed CRC")
						}
					} else {
						if isCRC {
							t.Fatalf("mutation of uncovered region caused CRCError: %+v", ce)
						}
						if err != nil {
							t.Fatalf("mutation of uncovered region should decode, got %v", err)
						}
					}
				})
			}
		})
	}
}

// ---------------------------------------------------------------------------
// Recovery stream helper: good frames around one bad frame whose CRC word is
// corrupted and whose ancillary tail carries a fake sync header.
// ---------------------------------------------------------------------------

type recoveryStream struct {
	v           crcVariant
	stream      []byte // full concatenation including the bad frame
	clean       []byte // the same stream with the bad frame removed
	badStored   uint16
	badComputed uint16
}

func buildRecoveryStream(t *testing.T, v crcVariant) *recoveryStream {
	t.Helper()
	const nFrames = 5
	badIndex := 2

	var stream, clean bytes.Buffer
	var badStored, badComputed uint16

	for i := 0; i < nFrames; i++ {
		if i == badIndex {
			// Build the bad frame with a fake sync in its ancillary tail.
			bad := buildCRCFrame(t, v, 100+i, true)
			fs := []byte{0xff, 0xfe, 0x40, 0xc0}
			if bad.ancByte+4 > len(bad.data) {
				t.Fatalf("no room for fake sync")
			}
			copy(bad.data[bad.ancByte:bad.ancByte+4], fs)
			if bad.data[bad.ancByte] != 0xff || bad.data[bad.ancByte+1] != 0xfe {
				t.Fatal("fake sync header not planted")
			}

			if v.name == "L2-joint-stereo" {
				// Corrupt a protected allocation field itself (the last bit
				// of the first 4-bit allocation index), leaving the stored
				// CRC valid for the original frame. The decoder must reject
				// this frame on the CRC mismatch and still resync exactly.
				crcFlipBit(bad.data, bad.allocRange[0]+3)
				badStored = bad.crc
				badComputed = refCRC16Ranges(bad.data, bad.hdrProtected, bad.allocRange, bad.scfsiRange)
			} else {
				// Corrupt the stored CRC word only; the body stays parseable.
				badComputed = bad.crc
				badStored = bad.crc ^ 0xffff
				binary.BigEndian.PutUint16(bad.data[4:6], badStored)
			}
			stream.Write(bad.data)
			// The clean reference omits the bad frame entirely.
			continue
		}

		good := buildCRCFrame(t, v, 100+i, false)
		stream.Write(good.data)
		clean.Write(good.data)
	}

	return &recoveryStream{
		v:           v,
		stream:      stream.Bytes(),
		clean:       clean.Bytes(),
		badStored:   badStored,
		badComputed: badComputed,
	}
}

// ---------------------------------------------------------------------------
// TestCRCRecovery: good / bad / good streams under different input chunking;
// the PCM of the frames after the rejected one must equal continuous
// decoding of the stream with the bad frame removed.
// ---------------------------------------------------------------------------

func TestCRCRecovery(t *testing.T) {
	variants := []crcVariant{
		{name: "L1-mono", layer: 1, mode: ModeMono, brIdx: 14, sfIdx: 1},
		{name: "L1-stereo", layer: 1, mode: ModeStereo, brIdx: 14, sfIdx: 1},
		{name: "L1-joint-stereo", layer: 1, mode: ModeJointStereo, ext: 3, brIdx: 14, sfIdx: 1},
		{name: "L2-mono", layer: 2, mode: ModeMono, brIdx: 10, sfIdx: 2},
		{name: "L2-stereo", layer: 2, mode: ModeStereo, brIdx: 14, sfIdx: 2},
		{name: "L2-joint-stereo", layer: 2, mode: ModeJointStereo, ext: 3, brIdx: 14, sfIdx: 2},
	}

	chunkSizes := []int{1, 2, 3, 7, 13, 64, 4096}

	for _, v := range variants {
		v := v
		t.Run(v.name, func(t *testing.T) {
			rs := buildRecoveryStream(t, v)

			// The default (CheckCRC off) path ignores the corrupted CRC and
			// happily decodes the bad frame's body: this is the legacy
			// behavior the strict mode changes.
			legacyBad, _, err := decodeCRCStream(t, rs.stream, 4096, false)
			if err != nil {
				t.Fatalf("legacy decode of recovery stream failed: %v", err)
			}
			if len(legacyBad) != 5 {
				t.Fatalf("legacy path should decode all 5 frames, got %d", len(legacyBad))
			}

			for _, chunk := range chunkSizes {
				chunk := chunk
				t.Run(crcChunkName(chunk), func(t *testing.T) {
					// Strict decode of the stream containing the bad frame.
					got, crcs, err := decodeCRCStream(t, rs.stream, chunk, true)
					if err != nil {
						t.Fatalf("strict recovery decode failed: %v", err)
					}
					if len(crcs) != 1 {
						t.Fatalf("expected exactly 1 CRCError, got %d: %+v", len(crcs), crcs)
					}
					if crcs[0].Stored != rs.badStored || crcs[0].Computed != rs.badComputed {
						t.Fatalf("CRCError fields = {Stored:%04x Computed:%04x}, want {Stored:%04x Computed:%04x}",
							crcs[0].Stored, crcs[0].Computed, rs.badStored, rs.badComputed)
					}

					// Reference: the same stream with the bad frame removed,
					// decoded through the strict path.
					want, refCRCs, err := decodeCRCStream(t, rs.clean, chunk, true)
					if err != nil {
						t.Fatalf("clean reference decode failed: %v", err)
					}
					if len(refCRCs) != 0 {
						t.Fatalf("clean reference produced CRC errors: %+v", refCRCs)
					}
					assertPCMFramesEqual(t, got, want)
					assertPCMNonZero(t, got)

					// The strict path must produce exactly the same PCM as
					// the legacy path on the clean stream.
					legacyClean, _, err := decodeCRCStream(t, rs.clean, chunk, false)
					if err != nil {
						t.Fatalf("legacy clean decode failed: %v", err)
					}
					assertPCMFramesEqual(t, got, legacyClean)
				})
			}

			// A rotating chunk reader exercises boundary-dependent buffering.
			t.Run("rotating-chunks", func(t *testing.T) {
				got, crcs, err := decodeCRCRotating(t, rs.stream, true)
				if err != nil {
					t.Fatalf("rotating-chunk decode failed: %v", err)
				}
				if len(crcs) != 1 {
					t.Fatalf("expected exactly 1 CRCError, got %d", len(crcs))
				}
				want, _, err := decodeCRCRotating(t, rs.clean, true)
				if err != nil {
					t.Fatalf("rotating clean decode failed: %v", err)
				}
				assertPCMFramesEqual(t, got, want)
			})
		})
	}
}

func crcChunkName(n int) string {
	return "chunk-" + strconv.Itoa(n)
}

// ---------------------------------------------------------------------------
// TestCRCReader: the existing Reader must surface the CRC error instead of
// swallowing it into successful PCM, and its output must match the Reader
// decoding the bad-frame-removed stream.
// ---------------------------------------------------------------------------

func TestCRCReader(t *testing.T) {
	variants := []crcVariant{
		{name: "L1-mono", layer: 1, mode: ModeMono, brIdx: 14, sfIdx: 1},
		{name: "L1-stereo", layer: 1, mode: ModeStereo, brIdx: 14, sfIdx: 1},
		{name: "L1-joint-stereo", layer: 1, mode: ModeJointStereo, ext: 3, brIdx: 14, sfIdx: 1},
		{name: "L2-mono", layer: 2, mode: ModeMono, brIdx: 10, sfIdx: 2},
		{name: "L2-stereo", layer: 2, mode: ModeStereo, brIdx: 14, sfIdx: 2},
		{name: "L2-joint-stereo", layer: 2, mode: ModeJointStereo, ext: 3, brIdx: 14, sfIdx: 2},
	}

	for _, v := range variants {
		v := v
		t.Run(v.name, func(t *testing.T) {
			rs := buildRecoveryStream(t, v)
			mono := v.mode == ModeMono

			for _, chunk := range []int{1, 37, 4096} {
				chunk := chunk
				t.Run(crcChunkName(chunk), func(t *testing.T) {
					gotBytes, gotCRCs := readAllCRCReader(t, rs.stream, chunk, true, mono)
					if len(gotCRCs) != 1 {
						t.Fatalf("Reader should surface exactly 1 CRCError, got %d", len(gotCRCs))
					}
					if gotCRCs[0].Stored != rs.badStored || gotCRCs[0].Computed != rs.badComputed {
						t.Fatalf("Reader CRCError fields mismatch: %+v vs stored %04x computed %04x",
							gotCRCs[0], rs.badStored, rs.badComputed)
					}

					wantBytes, wantCRCs := readAllCRCReader(t, rs.clean, chunk, true, mono)
					if len(wantCRCs) != 0 {
						t.Fatalf("clean Reader produced CRC errors: %d", len(wantCRCs))
					}
					if !bytes.Equal(gotBytes, wantBytes) {
						t.Fatalf("Reader PCM bytes differ from bad-frame-removed reference: got %d bytes, want %d",
							len(gotBytes), len(wantBytes))
					}
					if len(gotBytes) == 0 {
						t.Fatal("Reader produced no PCM at all")
					}
				})
			}
		})
	}
}

// readAllCRCReader drives an mpa.Reader to EOF, collecting all PCM bytes and
// every *CRCError that surfaces. After a CRCError it keeps reading, since the
// Decoder is already positioned at the next frame.
func readAllCRCReader(t *testing.T, data []byte, chunk int, check, mono bool) ([]byte, []*CRCError) {
	t.Helper()
	r := &Reader{
		Decoder: &Decoder{
			Input:    newCRCChunkReader(data, chunk),
			CheckCRC: check,
		},
		Format: S16_LE,
		Mono:   mono,
	}

	buf := make([]byte, 4096)
	var out []byte
	var crcErrs []*CRCError

	for {
		n, err := r.Read(buf)
		out = append(out, buf[:n]...)
		if err != nil {
			var ce *CRCError
			if errors.As(err, &ce) {
				crcErrs = append(crcErrs, ce)
				continue
			}
			if errors.Is(err, io.EOF) {
				return out, crcErrs
			}
			t.Fatalf("Reader.Read returned unexpected error: %v", err)
		}
	}
}

// ---------------------------------------------------------------------------
// TestCRCStrictEdges: unsupported ranges, truncation, I/O errors and config
// preservation across Input switches.
// ---------------------------------------------------------------------------

type crcSentinelReader struct{ err error }

func (r *crcSentinelReader) Read(p []byte) (int, error) { return 0, r.err }

func TestCRCStrictEdges(t *testing.T) {
	// Protected Layer III -> ErrUnsupportedCRC, even with a body too short to
	// parse, because the strict mode refuses to guess the protection range.
	l3 := crcHeader(crcVariant{layer: 3, mode: ModeMono, brIdx: 1, sfIdx: 0}, 0)
	l3Data := make([]byte, 64)
	binary.BigEndian.PutUint32(l3Data[0:4], l3)
	d := &Decoder{Input: bytes.NewReader(l3Data), CheckCRC: true}
	if err := d.DecodeFrame(); !errors.Is(err, ErrUnsupportedCRC) {
		t.Fatalf("protected Layer III: want ErrUnsupportedCRC, got %v", err)
	}

	// Protected free-format (bitrate_index == 0) Layer I -> ErrUnsupportedCRC.
	ff := crcHeader(crcVariant{layer: 1, mode: ModeMono, brIdx: 0, sfIdx: 0}, 0)
	ffData := make([]byte, 16)
	binary.BigEndian.PutUint32(ffData[0:4], ff)
	d = &Decoder{Input: bytes.NewReader(ffData), CheckCRC: true}
	if err := d.DecodeFrame(); !errors.Is(err, ErrUnsupportedCRC) {
		t.Fatalf("protected free-format: want ErrUnsupportedCRC, got %v", err)
	}

	// Unprotected Layer III takes the regular path and must not report
	// ErrUnsupportedCRC.
	l3Unprotected := crcHeader(crcVariant{layer: 3, mode: ModeStereo, brIdx: 8, sfIdx: 0}, 0)
	l3Unprotected |= 1 << 16 // protection_bit == 1
	_, l3Size := validateHeader(l3Unprotected)
	l3uData := make([]byte, l3Size)
	binary.BigEndian.PutUint32(l3uData[0:4], l3Unprotected)
	d = &Decoder{Input: bytes.NewReader(l3uData), CheckCRC: true}
	err := d.DecodeFrame()
	if errors.Is(err, ErrUnsupportedCRC) {
		t.Fatalf("unprotected Layer III must use the regular path, got %v", err)
	}

	// A truncated protected Layer I frame reports io.ErrUnexpectedEOF, not a
	// CRCError.
	f := buildCRCFrame(t, crcVariant{name: "L1-mono", layer: 1, mode: ModeMono, brIdx: 14, sfIdx: 1}, 7, false)
	truncated := f.data[:10] // header + CRC + a few allocation bits
	d = &Decoder{Input: bytes.NewReader(truncated), CheckCRC: true}
	err = d.DecodeFrame()
	if !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("truncated frame: want io.ErrUnexpectedEOF, got %v", err)
	}
	var ce *CRCError
	if errors.As(err, &ce) {
		t.Fatalf("truncated frame must not be reported as CRCError: %+v", ce)
	}

	// Underlying I/O errors are passed through verbatim.
	sentinel := errors.New("crc contract synthetic I/O failure")
	d = &Decoder{Input: &crcSentinelReader{err: sentinel}, CheckCRC: true}
	if err := d.DecodeFrame(); !errors.Is(err, sentinel) {
		t.Fatalf("I/O error not propagated: got %v", err)
	}

	// Switching Input resets the audio history but keeps CheckCRC.
	f0 := buildCRCFrame(t, crcVariant{name: "L1-mono", layer: 1, mode: ModeMono, brIdx: 14, sfIdx: 1}, 1, false)
	f1 := buildCRCFrame(t, crcVariant{name: "L1-mono", layer: 1, mode: ModeMono, brIdx: 14, sfIdx: 1}, 2, false)
	d = &Decoder{Input: bytes.NewReader(f0.data), CheckCRC: true}
	if err := d.DecodeFrame(); err != nil {
		t.Fatalf("first frame decode: %v", err)
	}
	if !d.CheckCRC {
		t.Fatal("CheckCRC should be set before Input switch")
	}
	d.Input = bytes.NewReader(f1.data)
	if err := d.DecodeFrame(); err != nil {
		t.Fatalf("frame after Input switch: %v", err)
	}
	if !d.CheckCRC {
		t.Fatal("CheckCRC must be preserved when Input changes")
	}

	// The zero value keeps the legacy behavior: a frame with a bad CRC is
	// decoded without any CRC error.
	bad := crcMutateFrame(f1, func(b []byte) { binary.BigEndian.PutUint16(b[4:6], 0x0000) })
	d = &Decoder{Input: bytes.NewReader(bad)} // CheckCRC defaults to false
	if d.CheckCRC {
		t.Fatal("CheckCRC must default to false")
	}
	if err := d.DecodeFrame(); err != nil {
		t.Fatalf("default-off decoder should ignore CRC, got %v", err)
	}
}
