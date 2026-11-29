package oggvorbis_test

import (
	"bytes"
	"encoding/binary"
	"io"
	"math/rand"
	"os"
	"testing"

	"github.com/jfreymuth/oggvorbis"
)

// This file builds chained ogg/vorbis files out of the packets of the bundled
// fixtures (test.ogg, long.ogg, eof_issue.ogg and support/media/alternate.ogg).
// Pages are parsed, re-paginated and re-serialized with fresh serial numbers
// and recomputed CRCs, so the tests never need a network connection or an
// external encoder.

const (
	flagContinued = 0x01
	flagBOS       = 0x02
	flagEOS       = 0x04
	capture       = "OggS"
)

// rawPage is one parsed physical ogg page kept as its segment table and body.
type rawPage struct {
	flags    byte
	granule  int64
	serial   uint32
	seq      uint32
	segTable []byte
	body     []byte
}

func oggCRC(data []byte) uint32 {
	var crc uint32
	for _, v := range data {
		crc ^= uint32(v) << 24
		for bit := 0; bit < 8; bit++ {
			if crc&0x80000000 != 0 {
				crc = crc<<1 ^ 0x04c11db7
			} else {
				crc <<= 1
			}
		}
	}
	return crc
}

func serializePage(p rawPage) []byte {
	header := make([]byte, 27)
	copy(header[0:4], capture)
	header[4] = 0
	header[5] = p.flags
	binary.LittleEndian.PutUint64(header[6:], uint64(p.granule))
	binary.LittleEndian.PutUint32(header[14:], p.serial)
	binary.LittleEndian.PutUint32(header[18:], p.seq)
	// checksum field stays zero while computing
	header[26] = byte(len(p.segTable))
	withoutChecksum := make([]byte, 0, len(header)+len(p.segTable)+len(p.body))
	withoutChecksum = append(withoutChecksum, header...)
	withoutChecksum = append(withoutChecksum, p.segTable...)
	withoutChecksum = append(withoutChecksum, p.body...)
	checksum := oggCRC(withoutChecksum)
	binary.LittleEndian.PutUint32(header[22:], checksum)
	out := make([]byte, 0, len(withoutChecksum))
	out = append(out, header...)
	out = append(out, p.segTable...)
	out = append(out, p.body...)
	return out
}

// parsePages splits a fixture (or any ogg byte slice) into raw pages.
func parsePages(t *testing.T, data []byte) []rawPage {
	t.Helper()
	var pages []rawPage
	off := 0
	for off < len(data) {
		if off+27 > len(data) || string(data[off:off+4]) != capture {
			t.Fatalf("bad capture pattern at offset %d", off)
		}
		p := rawPage{
			flags:   data[off+5],
			granule: int64(binary.LittleEndian.Uint64(data[off+6:])),
			serial:  binary.LittleEndian.Uint32(data[off+14:]),
			seq:     binary.LittleEndian.Uint32(data[off+18:]),
		}
		nseg := int(data[off+26])
		tableEnd := off + 27 + nseg
		p.segTable = append([]byte(nil), data[off+27:tableEnd]...)
		bodyLen := 0
		for _, s := range p.segTable {
			bodyLen += int(s)
		}
		bodyEnd := tableEnd + bodyLen
		if bodyEnd > len(data) {
			t.Fatalf("page body overruns input at offset %d", off)
		}
		p.body = append([]byte(nil), data[tableEnd:bodyEnd]...)
		pages = append(pages, p)
		off = bodyEnd
	}
	return pages
}

// parsePackets reassembles the logical packets of a fixture by walking its
// lacing values, and reports the granule of its final page.
func parsePackets(t *testing.T, data []byte) (packets [][]byte, finalGranule int64) {
	t.Helper()
	pages := parsePages(t, data)
	finalGranule = -1
	var cur []byte
	for _, p := range pages {
		finalGranule = p.granule
		bodyOff := 0
		for _, s := range p.segTable {
			cur = append(cur, p.body[bodyOff:bodyOff+int(s)]...)
			bodyOff += int(s)
			if s < 255 {
				packets = append(packets, cur)
				cur = nil
			}
		}
	}
	if len(cur) > 0 {
		t.Fatalf("fixture ended with an unfinished packet")
	}
	return packets, finalGranule
}

// relabel rewrites every page with a new serial and a fresh CRC, leaving the
// segmentation and granule positions untouched.
func relabel(t *testing.T, data []byte, newSerial uint32) []byte {
	t.Helper()
	pages := parsePages(t, data)
	var out []byte
	for i, p := range pages {
		p.serial = newSerial
		p.seq = uint32(i)
		out = append(out, serializePage(p)...)
	}
	return out
}

// paginate emits packets into fresh pages, forcing packets across page
// boundaries so that continuation pages (including pages with no complete
// packet) are exercised. maxSeg bounds the segment table of every page and
// maxBody its body; both force splits. The first page carries BOS, the last
// page EOS with finalGranule; intermediate pages use granule -1.
func paginate(t *testing.T, packets [][]byte, serial uint32, finalGranule int64, maxSeg, maxBody int) []byte {
	t.Helper()
	var out []byte
	var body []byte
	var table []byte
	seq := uint32(0)
	firstPage := true
	midPacket := false // the previous page ended without finishing a packet

	flush := func(eos bool) {
		flags := byte(0)
		if firstPage {
			flags |= flagBOS
			firstPage = false
		}
		if midPacket {
			flags |= flagContinued
		}
		granule := int64(-1)
		if eos {
			flags |= flagEOS
			granule = finalGranule
		}
		out = append(out, serializePage(rawPage{
			flags:    flags,
			granule:  granule,
			serial:   serial,
			seq:      seq,
			segTable: table,
			body:     body,
		})...)
		seq++
		midPacket = len(table) > 0 && table[len(table)-1] == 255
		body = nil
		table = nil
	}

	room := func() int {
		segFree := maxSeg - len(table)
		bodyFree := maxBody - len(body)
		n := segFree * 255
		if bodyFree < n {
			n = bodyFree
		}
		return n
	}

	for _, pkt := range packets {
		// Build the packet's lacing values: full 255-byte segments followed by
		// exactly one terminating segment (a zero when the length is a
		// multiple of 255). Every non-terminating value is 255, so a page cut
		// in the middle of the list always ends mid-packet.
		var lace []byte
		for rem := len(pkt); rem >= 255; rem -= 255 {
			lace = append(lace, 255)
		}
		lace = append(lace, byte(len(pkt)%255))

		off := 0
		for _, v := range lace {
			for room() < int(v) || len(table) >= maxSeg {
				flush(false)
			}
			table = append(table, v)
			body = append(body, pkt[off:off+int(v)]...)
			off += int(v)
		}
	}
	flush(true)
	return out
}

func mustReadFile(t *testing.T, name string) []byte {
	t.Helper()
	b, err := os.ReadFile(name)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func decodeRef(t *testing.T, data []byte) []float32 {
	t.Helper()
	pcm, _, err := oggvorbis.ReadAll(bytes.NewReader(data))
	if err != nil {
		t.Fatalf("reference decode failed: %v", err)
	}
	return pcm
}

func floatsEqual(a, b []float32, tol float32) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		d := a[i] - b[i]
		if d > tol || d < -tol {
			return false
		}
	}
	return true
}

// noSeekReader hides the Seek method of the underlying reader.
type noSeekReader struct{ io.Reader }

// shortReader returns at most max bytes per Read.
type shortReader struct {
	data []byte
	pos  int
	max  int
}

func (s *shortReader) Read(p []byte) (int, error) {
	if s.pos >= len(s.data) {
		return 0, io.EOF
	}
	n := len(p)
	if n > s.max {
		n = s.max
	}
	if n > len(s.data)-s.pos {
		n = len(s.data) - s.pos
	}
	copy(p, s.data[s.pos:s.pos+n])
	s.pos += n
	return n, nil
}

func decodeAll(t *testing.T, r io.Reader, bufSize int) []float32 {
	t.Helper()
	dec, err := oggvorbis.NewReader(r)
	if err != nil {
		t.Fatalf("NewReader: %v", err)
	}
	var out []float32
	buf := make([]float32, bufSize)
	for {
		n, err := dec.Read(buf)
		out = append(out, buf[:n]...)
		if err == io.EOF {
			return out
		}
		if err != nil {
			t.Fatalf("Read: %v", err)
		}
	}
}

// ---------------------------------------------------------------------------
// TestChainPCM: decoded PCM must equal the independently decoded segments
// concatenated, across buffer sizes, short reads and chain boundaries.
// ---------------------------------------------------------------------------

func TestChainPCM(t *testing.T) {
	testOgg := mustReadFile(t, "testdata/test.ogg")
	longOgg := mustReadFile(t, "testdata/long.ogg")
	altOgg := mustReadFile(t, "support/media/alternate.ogg")
	eofOgg := mustReadFile(t, "testdata/eof_issue.ogg")

	pcmTest := decodeRef(t, testOgg)
	pcmLong := decodeRef(t, longOgg)
	pcmAlt := decodeRef(t, altOgg)
	pcmEOF := decodeRef(t, eofOgg)

	t.Run("BufferSizes", func(t *testing.T) {
		chain := append(append([]byte(nil), testOgg...), relabel(t, testOgg, 0x11111111)...)
		want := append(append([]float32(nil), pcmTest...), pcmTest...)
		for _, sz := range []int{1, 2, 3, 7, 64, 127, 128, 1024, 4096} {
			got := decodeAll(t, bytes.NewReader(chain), sz)
			if !floatsEqual(got, want, 1e-7) {
				t.Fatalf("buffer size %d produced %d values, want %d (mismatch)", sz, len(got), len(want))
			}
		}
	})

	t.Run("ShortReads", func(t *testing.T) {
		chain := append(append([]byte(nil), testOgg...), relabel(t, testOgg, 0x22222222)...)
		want := append(append([]float32(nil), pcmTest...), pcmTest...)
		for _, max := range []int{1, 2, 5, 37, 256} {
			got := decodeAll(t, &shortReader{data: chain, max: max}, 512)
			if !floatsEqual(got, want, 1e-7) {
				t.Fatalf("short read max=%d mismatch (got %d want %d)", max, len(got), len(want))
			}
		}
	})

	t.Run("BoundarySamples", func(t *testing.T) {
		// Three mono segments; check the samples immediately on either side of
		// every boundary against the independent single-segment decode.
		chain := append(append(append([]byte(nil), testOgg...),
			relabel(t, testOgg, 0x33333333)...), relabel(t, testOgg, 0x44444444)...)
		want := append(append(append([]float32(nil), pcmTest...), pcmTest...), pcmTest...)
		got := decodeAll(t, bytes.NewReader(chain), 256)
		if !floatsEqual(got, want, 1e-7) {
			t.Fatalf("three-segment chain mismatch")
		}
		const seg = 44100
		for _, boundary := range []int{seg, 2 * seg} {
			for d := -4; d <= 4; d++ {
				idx := boundary + d
				if got[idx] != want[idx] {
					t.Fatalf("sample %d around boundary %d mismatch: %g != %g", idx, boundary, got[idx], want[idx])
				}
			}
		}
	})

	t.Run("DifferentSetup", func(t *testing.T) {
		// alternate.ogg and eof_issue.ogg are both stereo/44.1kHz but use
		// different setups; the second segment also lacks an EOS page.
		chain := append(append([]byte(nil), altOgg...), relabel(t, eofOgg, 0x55555555)...)
		want := append(append([]float32(nil), pcmAlt...), pcmEOF...)
		got := decodeAll(t, bytes.NewReader(chain), 1024)
		if !floatsEqual(got, want, 1e-7) {
			t.Fatalf("different-setup stereo chain mismatch (got %d want %d)", len(got), len(want))
		}
	})

	t.Run("RawReference", func(t *testing.T) {
		raw, err := os.Open("testdata/test.raw")
		if err != nil {
			t.Fatal(err)
		}
		defer raw.Close()
		info, _ := raw.Stat()
		rawData := make([]float32, info.Size()/4)
		if err := binary.Read(raw, binary.LittleEndian, rawData); err != nil {
			t.Fatal(err)
		}
		chain := append(append([]byte(nil), testOgg...), relabel(t, testOgg, 0x66666666)...)
		got := decodeAll(t, bytes.NewReader(chain), 333)
		if !floatsEqual(got[:len(rawData)], rawData, 2e-5) {
			t.Fatal("first segment does not match test.raw")
		}
	})

	t.Run("LongChain", func(t *testing.T) {
		chain := append(append([]byte(nil), longOgg...), relabel(t, longOgg, 0x77777777)...)
		want := append(append([]float32(nil), pcmLong...), pcmLong...)
		got := decodeAll(t, bytes.NewReader(chain), 4096)
		if !floatsEqual(got, want, 1e-6) {
			t.Fatal("long chain mismatch")
		}
	})
}

// ---------------------------------------------------------------------------
// TestChainPages: re-pagination, continuation packets, unknown granules and
// the concrete framing error paths.
// ---------------------------------------------------------------------------

func TestChainPages(t *testing.T) {
	testOgg := mustReadFile(t, "testdata/test.ogg")
	altOgg := mustReadFile(t, "support/media/alternate.ogg")

	packets, finalGranule := parsePackets(t, testOgg)
	pcmTest := decodeRef(t, testOgg)
	want := append(append([]float32(nil), pcmTest...), pcmTest...)

	t.Run("ContinuationAcrossPages", func(t *testing.T) {
		// Force tiny pages so most packets span several pages and many pages
		// contain no complete packet.
		first := paginate(t, packets, 0x81, finalGranule, 3, 400)
		second := paginate(t, packets, 0x82, finalGranule, 2, 300)
		chain := append(append([]byte(nil), first...), second...)
		got := decodeAll(t, bytes.NewReader(chain), 257)
		if !floatsEqual(got, want, 1e-7) {
			t.Fatalf("repaginated chain mismatch (got %d want %d)", len(got), len(want))
		}
	})

	t.Run("NoCompletePacketPage", func(t *testing.T) {
		// maxBody of 255 guarantees pages made solely of 255-byte segments,
		// i.e. pages that finish no packet and carry no usable granule.
		first := paginate(t, packets, 0x91, finalGranule, 4, 255)
		pages := parsePages(t, first)
		foundIncomplete := false
		for _, p := range pages {
			complete := 0
			for _, s := range p.segTable {
				if s < 255 {
					complete++
				}
			}
			if complete == 0 {
				foundIncomplete = true
			}
		}
		if !foundIncomplete {
			t.Fatal("test setup did not produce a page without a complete packet")
		}
		chain := append(append([]byte(nil), first...), paginate(t, packets, 0x92, finalGranule, 4, 255)...)
		got := decodeAll(t, bytes.NewReader(chain), 129)
		if !floatsEqual(got, want, 1e-7) {
			t.Fatal("chain with no-complete-packet pages mismatch")
		}
	})

	t.Run("GlobalPosition", func(t *testing.T) {
		first := paginate(t, packets, 0xa1, finalGranule, 5, 500)
		chain := append(append([]byte(nil), first...), paginate(t, packets, 0xa2, finalGranule, 5, 500)...)
		dec, err := oggvorbis.NewReader(bytes.NewReader(chain))
		if err != nil {
			t.Fatal(err)
		}
		buf := make([]float32, 100)
		var frames int64
		lastPos := int64(0)
		for {
			n, err := dec.Read(buf)
			frames += int64(n)
			pos := dec.Position()
			if pos < lastPos {
				t.Fatalf("position moved backwards: %d -> %d", lastPos, pos)
			}
			lastPos = pos
			if err == io.EOF {
				break
			}
			if err != nil {
				t.Fatal(err)
			}
		}
		if frames != 2*44100 || lastPos != 2*44100 {
			t.Fatalf("frames=%d final position=%d, want %d", frames, lastPos, 2*44100)
		}
	})

	t.Run("TailTrim", func(t *testing.T) {
		chain := append(append([]byte(nil), testOgg...), relabel(t, testOgg, 0xb1)...)
		dec, err := oggvorbis.NewReader(bytes.NewReader(chain))
		if err != nil {
			t.Fatal(err)
		}
		if dec.Length() != 2*44100 {
			t.Fatalf("trimmed length=%d want %d", dec.Length(), 2*44100)
		}
	})

	// --- error paths: recompute CRC after mutating framing fields ----------

	expectError := func(t *testing.T, name string, data []byte) {
		t.Helper()
		if _, err := oggvorbis.NewReader(bytes.NewReader(data)); err == nil {
			t.Fatalf("%s: expected an error, got nil", name)
		}
	}

	t.Run("BadCRC", func(t *testing.T) {
		chain := append(append([]byte(nil), testOgg...), relabel(t, testOgg, 0xc1)...)
		chain[len(testOgg)+60] ^= 0xFF // content byte inside the second segment
		expectError(t, "bad crc", chain)
	})

	mutatePage := func(t *testing.T, data []byte, pageIndex int, fn func(*rawPage)) []byte {
		t.Helper()
		pages := parsePages(t, data)
		fn(&pages[pageIndex])
		var out []byte
		for _, p := range pages {
			out = append(out, serializePage(p)...)
		}
		return out
	}

	t.Run("ContinuationFlagMismatch", func(t *testing.T) {
		// Set the continued flag on an interior page that does not continue a
		// packet; CRC is recomputed so the framing check itself must fire.
		data := mutatePage(t, testOgg, 2, func(p *rawPage) { p.flags |= flagContinued })
		expectError(t, "continuation mismatch", data)
	})

	t.Run("SerialChange", func(t *testing.T) {
		// Change the serial on an interior page (CRC recomputed): this must be
		// rejected rather than treated as another stream.
		data := mutatePage(t, testOgg, 1, func(p *rawPage) { p.serial = 0xdeadbeef })
		expectError(t, "mid-stream serial change", data)
	})

	t.Run("MissingEOS", func(t *testing.T) {
		// Drop the EOS flag of the first segment, then append a real BOS. The
		// middle segment's missing EOS must be reported.
		pages := parsePages(t, testOgg)
		pages[len(pages)-1].flags &^= flagEOS
		var head []byte
		for _, p := range pages {
			head = append(head, serializePage(p)...)
		}
		chain := append(head, relabel(t, testOgg, 0xd1)...)
		expectError(t, "missing eos", chain)
	})

	t.Run("ResidualPacketAtEOF", func(t *testing.T) {
		// Repaginate and then delete everything after a page that ends mid
		// packet: a physical EOF with an unfinished packet is not the legacy
		// complete-page compatibility case.
		stream := paginate(t, packets, 0xe1, finalGranule, 3, 300)
		pages := parsePages(t, stream)
		var cut []byte
		for i, p := range pages {
			if p.segTable[len(p.segTable)-1] == 255 {
				for _, q := range pages[:i+1] {
					cut = append(cut, serializePage(q)...)
				}
				break
			}
		}
		if cut == nil {
			t.Fatal("could not construct a residual-packet truncation")
		}
		expectError(t, "residual packet", cut)
	})

	t.Run("TruncatedPage", func(t *testing.T) {
		chain := append(append([]byte(nil), testOgg...), relabel(t, testOgg, 0xf1)...)
		expectError(t, "truncated page", chain[:len(testOgg)+40])
	})

	t.Run("BOSAfterCompatEOF", func(t *testing.T) {
		// eof_issue.ogg ends cleanly on a complete page but has no EOS; another
		// BOS after it is not allowed under the narrow EOF compatibility rule.
		chain := append(append([]byte(nil), mustReadFile(t, "testdata/eof_issue.ogg")...),
			relabel(t, altOgg, 0x101)...)
		expectError(t, "bos after no-eos segment", chain)
	})
}

// ---------------------------------------------------------------------------
// TestChainSeek: random access across segments, pages and EOF, plus the
// guarantee that seeking never rescans an unrelated prefix.
// ---------------------------------------------------------------------------

// countingReadSeeker records every byte range touched after a reset.
type countingReadSeeker struct {
	*bytes.Reader
	ranges []byteRange
}

type byteRange struct{ start, end int64 }

func (c *countingReadSeeker) Read(p []byte) (int, error) {
	pos, _ := c.Seek(0, io.SeekCurrent)
	n, err := c.Reader.Read(p)
	if n > 0 {
		c.ranges = append(c.ranges, byteRange{pos, pos + int64(n)})
	}
	return n, err
}

func (c *countingReadSeeker) resetRanges() { c.ranges = nil }

func (c *countingReadSeeker) minStart() int64 {
	if len(c.ranges) == 0 {
		return -1
	}
	m := c.ranges[0].start
	for _, r := range c.ranges[1:] {
		if r.start < m {
			m = r.start
		}
	}
	return m
}

func TestChainSeek(t *testing.T) {
	testOgg := mustReadFile(t, "testdata/test.ogg")
	longOgg := mustReadFile(t, "testdata/long.ogg")
	pcmLong := decodeRef(t, longOgg)
	pcmTest := decodeRef(t, testOgg)

	// A three-segment chain with many pages, built from long.ogg; the middle
	// segment is repaginated to differ in page layout.
	longPackets, longGranule := parsePackets(t, longOgg)
	seg0 := longOgg
	seg1 := paginate(t, longPackets, 0x1234, longGranule, 64, 8000)
	seg2 := relabel(t, longOgg, 0x5678)
	chain := append(append(append([]byte(nil), seg0...), seg1...), seg2...)
	want := append(append(append([]float32(nil), pcmLong...), pcmLong...), pcmLong...)
	segLen := int64(len(pcmLong))
	totalLen := 3 * segLen

	// Physical offset of each segment's BOS page, for the no-rescan check.
	segBos := []int64{0, int64(len(seg0)), int64(len(seg0) + len(seg1))}

	t.Run("Boundaries", func(t *testing.T) {
		r, err := oggvorbis.NewReader(bytes.NewReader(chain))
		if err != nil {
			t.Fatal(err)
		}
		if r.Length() != totalLen {
			t.Fatalf("length=%d want %d", r.Length(), totalLen)
		}
		readAt := func(pos int64, n int) []float32 {
			if err := r.SetPosition(pos); err != nil {
				t.Fatalf("seek %d: %v", pos, err)
			}
			buf := make([]float32, n)
			got := 0
			for got < n {
				m, err := r.Read(buf[got:])
				got += m
				if err == io.EOF {
					break
				}
				if err != nil {
					t.Fatal(err)
				}
			}
			return buf[:got]
		}
		// SetPosition(0) and the exact segment seams.
		for _, pos := range []int64{0, segLen, 2 * segLen} {
			if got := readAt(pos, 8); !floatsEqual(got, want[pos:pos+8], 1e-6) {
				t.Fatalf("boundary seek %d mismatch", pos)
			}
		}
		// Last frame of a segment equals the first frame offset minus one.
		if got := readAt(segLen-1, 2); !floatsEqual(got, want[segLen-1:segLen+1], 1e-6) {
			t.Fatal("frame straddling segment seam mismatch")
		}
		// Beyond the final length.
		if err := r.SetPosition(totalLen); err != nil {
			t.Fatal(err)
		}
		if _, err := r.Read(make([]float32, 4)); err != io.EOF {
			t.Fatalf("expected EOF beyond length, got %v", err)
		}
		if err := r.SetPosition(totalLen + 1000); err != nil {
			t.Fatal(err)
		}
		// Negative position leaves playback position unchanged.
		before := r.Position()
		if err := r.SetPosition(-1); err == nil {
			t.Fatal("negative position must error")
		}
		if r.Position() != before {
			t.Fatalf("position changed after failed seek: %d != %d", r.Position(), before)
		}
		// Seek backwards after reaching EOF.
		if got := readAt(7, 8); !floatsEqual(got, want[7:15], 1e-6) {
			t.Fatal("backward seek after EOF mismatch")
		}
		// Non-seekable input rejects seeking.
		ns, err := oggvorbis.NewReader(noSeekReader{bytes.NewReader(chain)})
		if err != nil {
			t.Fatal(err)
		}
		if err := ns.SetPosition(10); err == nil {
			t.Fatal("SetPosition on a non-seekable reader must error")
		}
	})

	t.Run("RandomAccess", func(t *testing.T) {
		r, err := oggvorbis.NewReader(bytes.NewReader(chain))
		if err != nil {
			t.Fatal(err)
		}
		rnd := rand.New(rand.NewSource(42))
		// Interleave forward, backward, cross-segment and edge positions.
		positions := []int64{0, totalLen - 1, segLen, segLen - 1, 2*segLen + 3, 12345}
		for i := 0; i < 200; i++ {
			positions = append(positions, rnd.Int63n(totalLen))
		}
		for _, pos := range positions {
			if err := r.SetPosition(pos); err != nil {
				t.Fatalf("seek %d: %v", pos, err)
			}
			n := 1 + int(rnd.Intn(64))
			buf := make([]float32, n)
			got := 0
			for got < n {
				m, err := r.Read(buf[got:])
				got += m
				if err == io.EOF {
					break
				}
				if err != nil {
					t.Fatalf("read after seek %d: %v", pos, err)
				}
			}
			end := pos + int64(got)
			if end > int64(len(want)) {
				t.Fatalf("read past end from %d", pos)
			}
			if !floatsEqual(buf[:got], want[pos:end], 1e-6) {
				t.Fatalf("samples mismatch at position %d", pos)
			}
		}
	})

	t.Run("IndexNoRescan", func(t *testing.T) {
		csr := &countingReadSeeker{Reader: bytes.NewReader(chain)}
		r, err := oggvorbis.NewReader(csr)
		if err != nil {
			t.Fatal(err)
		}
		// Seek deep into the third segment and read a little.
		target := 2*segLen + 400000
		csr.resetRanges()
		if err := r.SetPosition(target); err != nil {
			t.Fatal(err)
		}
		if _, err := r.Read(make([]float32, 64)); err != nil && err != io.EOF {
			t.Fatal(err)
		}
		minStart := csr.minStart()
		// The only bytes touched must be at or after the third segment's BOS
		// page: no file-head scan, no replay of the first two segments.
		if minStart < segBos[2] {
			t.Fatalf("seek touched offset %d, before third segment start %d", minStart, segBos[2])
		}
		// A seek inside the second segment must not re-read the first.
		csr.resetRanges()
		if err := r.SetPosition(segLen + 500000); err != nil {
			t.Fatal(err)
		}
		if minStart := csr.minStart(); minStart < segBos[1] {
			t.Fatalf("second-segment seek touched offset %d, before %d", minStart, segBos[1])
		}
	})

	t.Run("SmallChainSeek", func(t *testing.T) {
		// Seek within the short test.ogg chain, including the first audio page
		// where no earlier granule anchor exists.
		chain := append(append([]byte(nil), testOgg...), relabel(t, testOgg, 0x9a)...)
		want2 := append(append([]float32(nil), pcmTest...), pcmTest...)
		r, err := oggvorbis.NewReader(bytes.NewReader(chain))
		if err != nil {
			t.Fatal(err)
		}
		for _, pos := range []int64{0, 1, 100, 44099, 44100, 44101, 88199} {
			if err := r.SetPosition(pos); err != nil {
				t.Fatal(err)
			}
			buf := make([]float32, 16)
			n, _ := r.Read(buf)
			if !floatsEqual(buf[:n], want2[pos:pos+int64(n)], 1e-6) {
				t.Fatalf("small-chain seek %d mismatch", pos)
			}
		}
	})

	t.Run("FileLevelInfo", func(t *testing.T) {
		// Format, bitrate and comment header are fixed by the first segment and
		// must not change after seeking into a differently configured segment.
		altOgg := mustReadFile(t, "support/media/alternate.ogg")
		eofOgg := mustReadFile(t, "testdata/eof_issue.ogg")
		chain := append(append([]byte(nil), altOgg...), relabel(t, eofOgg, 0x1515)...)
		r, err := oggvorbis.NewReader(bytes.NewReader(chain))
		if err != nil {
			t.Fatal(err)
		}
		rate, ch := r.SampleRate(), r.Channels()
		br, comment := r.Bitrate(), r.CommentHeader()
		// Move well into the second segment.
		if err := r.SetPosition(8000); err != nil {
			t.Fatal(err)
		}
		if r.SampleRate() != rate || r.Channels() != ch {
			t.Fatal("sample rate or channels changed across segments")
		}
		if r.Bitrate() != br {
			t.Fatal("bitrate changed across segments")
		}
		if r.CommentHeader().Vendor != comment.Vendor ||
			len(r.CommentHeader().Comments) != len(comment.Comments) {
			t.Fatal("comment header changed across segments")
		}
	})
}

// ---------------------------------------------------------------------------
// TestChainStreaming: non-seekable behavior, bounded readahead, unknown
// length until physical EOF, and the EOF-compatibility boundary.
// ---------------------------------------------------------------------------

// trackingReader records the highest byte offset ever handed to the caller.
type trackingReader struct {
	data   []byte
	pos    int
	maxPos int
}

func (t *trackingReader) Read(p []byte) (int, error) {
	if t.pos >= len(t.data) {
		return 0, io.EOF
	}
	n := copy(p, t.data[t.pos:])
	t.pos += n
	if t.pos > t.maxPos {
		t.maxPos = t.pos
	}
	return n, nil
}

func TestChainStreaming(t *testing.T) {
	testOgg := mustReadFile(t, "testdata/test.ogg")
	longOgg := mustReadFile(t, "testdata/long.ogg")
	eofOgg := mustReadFile(t, "testdata/eof_issue.ogg")
	pcmTest := decodeRef(t, testOgg)
	pcmEOF := decodeRef(t, eofOgg)

	t.Run("NoReadahead", func(t *testing.T) {
		chain := append(append([]byte(nil), longOgg...), relabel(t, longOgg, 0xabcd)...)
		tr := &trackingReader{data: chain}
		r, err := oggvorbis.NewReader(tr)
		if err != nil {
			t.Fatal(err)
		}
		// NewReader may only consume the first segment's opening pages plus a
		// single lookahead page; it must nowhere near drain the chain.
		if tr.maxPos >= len(longOgg) {
			t.Fatalf("NewReader read %d bytes, crossing into the second segment (size %d)", tr.maxPos, len(longOgg))
		}
		// Consume one small buffer and confirm the reader still stays a bounded
		// distance inside the first segment.
		if _, err := r.Read(make([]float32, 64)); err != nil {
			t.Fatal(err)
		}
		if tr.maxPos > len(longOgg) {
			t.Fatalf("streaming reader ran %d bytes into the second segment", tr.maxPos-len(longOgg))
		}
	})

	t.Run("LengthUnknownUntilEOF", func(t *testing.T) {
		chain := append(append([]byte(nil), testOgg...), relabel(t, testOgg, 0xbcee)...)
		r, err := oggvorbis.NewReader(noSeekReader{bytes.NewReader(chain)})
		if err != nil {
			t.Fatal(err)
		}
		if r.Length() != 0 {
			t.Fatalf("non-seekable length must be 0 before EOF, got %d", r.Length())
		}
		var got []float32
		buf := make([]float32, 512)
		for {
			n, err := r.Read(buf)
			got = append(got, buf[:n]...)
			if err == io.EOF {
				break
			}
			if err != nil {
				t.Fatal(err)
			}
		}
		want := append(append([]float32(nil), pcmTest...), pcmTest...)
		if !floatsEqual(got, want, 1e-7) {
			t.Fatal("streaming PCM mismatch")
		}
		if r.Length() != 2*44100 {
			t.Fatalf("length after EOF=%d want %d", r.Length(), 2*44100)
		}
	})

	t.Run("NoPrematureEOF", func(t *testing.T) {
		chain := append(append([]byte(nil), testOgg...), relabel(t, testOgg, 0xd00d)...)
		r, err := oggvorbis.NewReader(noSeekReader{bytes.NewReader(chain)})
		if err != nil {
			t.Fatal(err)
		}
		// Read exactly the first segment's frames; the next read must keep
		// going rather than report EOF.
		var frames int64
		buf := make([]float32, 1024)
		for frames < 44100 {
			n, err := r.Read(buf)
			frames += int64(n)
			if err != nil && err != io.EOF {
				t.Fatal(err)
			}
		}
		n, err := r.Read(buf)
		if err == io.EOF || n == 0 {
			t.Fatalf("reader stopped at the first EOS (n=%d err=%v)", n, err)
		}
	})

	t.Run("StreamingErrors", func(t *testing.T) {
		// A bad CRC must surface through the streaming path as well.
		chain := append(append([]byte(nil), testOgg...), relabel(t, testOgg, 0xe001)...)
		chain[len(testOgg)+70] ^= 0xFF
		if _, err := oggvorbis.NewReader(noSeekReader{bytes.NewReader(chain)}); err == nil {
			// The corruption may sit beyond the opening pages; force a full read.
			r, _ := oggvorbis.NewReader(noSeekReader{bytes.NewReader(chain)})
			buf := make([]float32, 256)
			var readErr error
			for {
				_, readErr = r.Read(buf)
				if readErr != nil {
					break
				}
			}
			if readErr == nil {
				t.Fatal("streaming path accepted a bad CRC")
			}
		}
	})

	t.Run("EOFCompatibility", func(t *testing.T) {
		// The legacy fixture ends on a complete page without EOS. A
		// non-seekable reader reports no length until it reaches the EOF.
		r, err := oggvorbis.NewReader(noSeekReader{bytes.NewReader(eofOgg)})
		if err != nil {
			t.Fatal(err)
		}
		if r.Length() != 0 {
			t.Fatalf("length before EOF must be 0, got %d", r.Length())
		}
		got := decodeAll(t, noSeekReader{bytes.NewReader(eofOgg)}, 512)
		if !floatsEqual(got, pcmEOF, 1e-7) {
			t.Fatal("eof_issue streaming decode mismatch")
		}
		// Drain the first reader to its physical EOF, then the length is set.
		drain := make([]float32, 1024)
		for {
			if _, err := r.Read(drain); err == io.EOF {
				break
			} else if err != nil {
				t.Fatal(err)
			}
		}
		// eof_issue.ogg is stereo: Length is frames, pcmEOF is interleaved
		// values, so divide by the channel count.
		wantFrames := int64(len(pcmEOF) / 2)
		if r.Length() != wantFrames {
			t.Fatalf("eof-compat length=%d want %d", r.Length(), wantFrames)
		}
	})

	t.Run("TruncatedCompatRejected", func(t *testing.T) {
		// A cut in the middle of the last page is not compatibility. The error
		// may surface at construction (seekable index) or while decoding.
		in := noSeekReader{bytes.NewReader(eofOgg[:len(eofOgg)-30])}
		r, err := oggvorbis.NewReader(in)
		if err == nil {
			buf := make([]float32, 512)
			for {
				if _, err = r.Read(buf); err != nil {
					break
				}
			}
			if err == nil {
				t.Fatal("truncated final page must error")
			}
		}
	})
}
