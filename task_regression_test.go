package mp4

import (
	"bytes"
	"encoding/binary"
	"math/big"
	"strings"
	"testing"

	"github.com/alfg/mp4/atom"
	"github.com/alfg/mp4/task_support/taskcheck"
)

// recordedSpan is one ReaderAt.ReadAt call: the half-open byte range
// [Offset, Offset+Length) that was requested.
type recordedSpan struct {
	Offset int64
	Length int64
}

// recordingReaderAt delegates to a bytes.Reader while recording every read
// range, so a test can prove which parts of the file a query touches.
type recordingReaderAt struct {
	r     *bytes.Reader
	spans []recordedSpan
}

func (m *recordingReaderAt) ReadAt(p []byte, off int64) (int, error) {
	m.spans = append(m.spans, recordedSpan{Offset: off, Length: int64(len(p))})
	return m.r.ReadAt(p, off)
}

func TestTaskRegression(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// ---- box builders (small, self-contained MP4 fixtures) ----
		box := func(tag string, payload []byte) []byte {
			out := make([]byte, len(payload)+8)
			binary.BigEndian.PutUint32(out, uint32(len(out)))
			copy(out[4:], tag)
			copy(out[8:], payload)
			return out
		}
		aff := func(v int64) uint32 { return uint32(v << 16) }
		negAff := func() uint32 { var n int32 = -1 << 16; return uint32(n) }
		const wPersp uint32 = 1 << 30 // 2.30 encoding of 1.0
		setMatrix := func(tk []byte, words [9]uint32) {
			for i := 0; i < 9; i++ {
				binary.BigEndian.PutUint32(tk[40+4*i:], words[i])
			}
		}
		paspBox := func(h, v uint32) []byte {
			p := make([]byte, 8)
			binary.BigEndian.PutUint32(p[0:4], h)
			binary.BigEndian.PutUint32(p[4:8], v)
			return box("pasp", p)
		}
		clapBox := func(vals [8]int32) []byte {
			p := make([]byte, 32)
			for i, v := range vals {
				binary.BigEndian.PutUint32(p[4*i:], uint32(v))
			}
			return box("clap", p)
		}
		avc1Box := func(width, height uint16, exts ...[]byte) []byte {
			p := make([]byte, 78)
			binary.BigEndian.PutUint16(p[24:26], width)
			binary.BigEndian.PutUint16(p[26:28], height)
			for _, e := range exts {
				p = append(p, e...)
			}
			return box("avc1", p)
		}
		trakBox := func(trackID uint32, mat [9]uint32, entries ...[]byte) []byte {
			tk := make([]byte, 84)
			binary.BigEndian.PutUint32(tk[12:16], trackID)
			setMatrix(tk, mat)
			stsd := make([]byte, 8)
			binary.BigEndian.PutUint32(stsd[4:8], uint32(len(entries)))
			for _, e := range entries {
				stsd = append(stsd, e...)
			}
			mdia := box("mdia", box("minf", box("stbl", box("stsd", stsd))))
			trakPayload := append(box("tkhd", tk), mdia...)
			return box("trak", trakPayload)
		}
		// File with an moov followed by an mdat carrying a sentinel payload.
		buildFile := func(trak []byte) ([]byte, int64, int64) {
			moov := box("moov", trak)
			mdatPayload := bytes.Repeat([]byte{0xAB}, 64)
			mdat := box("mdat", mdatPayload)
			data := append(append([]byte{}, moov...), mdat...)
			payloadBegin := int64(len(moov)) + 8 // skip mdat 8-byte header
			payloadEnd := int64(len(data))
			return data, payloadBegin, payloadEnd
		}
		open := func(data []byte) (*atom.Mp4Reader, *recordingReaderAt) {
			rec := &recordingReaderAt{r: bytes.NewReader(data)}
			r, err := OpenFromReader(rec, int64(len(data)))
			if err != nil {
				t.Fatalf("open: %v", err)
			}
			return r, rec
		}
		ratEq := func(got *big.Rat, n, d int64) bool {
			return got != nil && got.Cmp(big.NewRat(n, d)) == 0
		}
		checkCorner := func(idx int, p atom.RationalPoint, xn, xd, yn, yd int64) {
			c.Check(ratEq(p.X, xn, xd), "fixture corner %d X = %s, want %d/%d", idx, ratString(p.X), xn, xd)
			c.Check(ratEq(p.Y, yn, yd), "fixture corner %d Y = %s, want %d/%d", idx, ratString(p.Y), yn, yd)
		}

		// ============ Fixture A: portrait, non-square pixels, offset clap ============
		// coded 4x6; pasp 3:2; clap capW=2 capH=4 offH=+1/2 offV=-1/2;
		// matrix = 90deg rotation (a=0 b=1 c=-1 d=0), tx=5 ty=7.
		clapA := clapBox([8]int32{2, 1, 4, 1, 1, 2, -1, 2})
		matA := [9]uint32{0, aff(1), 0, negAff(), 0, 0, aff(5), aff(7), wPersp}
		dataA, mdatBeginA, mdatEndA := buildFile(trakBox(7, matA, avc1Box(4, 6, paspBox(3, 2), clapA)))
		rA, recA := open(dataA)
		recA.spans = nil // isolate the reads performed by the query itself
		gA, err := rA.QueryDisplayGeometry(7, 1)
		c.Check(err == nil, "fixture A query failed: %v", err)
		if err == nil {
			c.Check(gA.CodedWidth == 4 && gA.CodedHeight == 6, "fixture A coded size = %dx%d", gA.CodedWidth, gA.CodedHeight)
			c.Check(gA.CropSource == atom.CropClap, "fixture A crop source = %v, want clap", gA.CropSource)
			c.Check(gA.PixelAspectSource == atom.SourceMetadata, "fixture A pasp source = %v, want metadata", gA.PixelAspectSource)
			c.Check(gA.PixelAspectHSpacing == 3 && gA.PixelAspectVSpacing == 2, "fixture A pasp = %d:%d", gA.PixelAspectHSpacing, gA.PixelAspectVSpacing)
			// Returned coded-domain crop (horizontal axis carries the clap half-scale).
			c.Check(ratEq(gA.Crop.Left, 3, 4), "fixture A crop left = %s, want 3/4", ratString(gA.Crop.Left))
			c.Check(ratEq(gA.Crop.Right, 7, 4), "fixture A crop right = %s, want 7/4", ratString(gA.Crop.Right))
			c.Check(ratEq(gA.Crop.Top, 1, 2), "fixture A crop top = %s, want 1/2", ratString(gA.Crop.Top))
			c.Check(ratEq(gA.Crop.Bottom, 9, 2), "fixture A crop bottom = %s, want 9/2", ratString(gA.Crop.Bottom))
			// Hand-computed screen corners: X = -y + 5, Y = x + 7.
			wantA := [4][6]int64{
				{9, 2, 65, 8}, // TL
				{9, 2, 77, 8}, // TR
				{1, 2, 77, 8}, // BR
				{1, 2, 65, 8}, // BL
			}
			for i, w := range wantA {
				checkCorner(i, gA.Corners[i], w[0], w[1], w[2], w[3])
			}
			// Bounding box derived from the same four corners.
			c.Check(ratEq(gA.Bounds.Left, 1, 2) && ratEq(gA.Bounds.Right, 9, 2), "fixture A bounds X = %s..%s", ratString(gA.Bounds.Left), ratString(gA.Bounds.Right))
			c.Check(ratEq(gA.Bounds.Top, 65, 8) && ratEq(gA.Bounds.Bottom, 77, 8), "fixture A bounds Y = %s..%s", ratString(gA.Bounds.Top), ratString(gA.Bounds.Bottom))
		}
		// The query must not read mdat payload: every span stays before its body.
		c.Check(len(recA.spans) > 0, "fixture A query performed no reads")
		for _, s := range recA.spans {
			end := s.Offset + s.Length
			c.Check(!(s.Offset < mdatEndA && end > mdatBeginA), "fixture A read %d+%d enters mdat body [%d,%d)", s.Offset, s.Length, mdatBeginA, mdatEndA)
		}

		// ============ Fixture B: horizontal mirror, corner mapping preserved ============
		// coded 4x2; no clap (full-frame default); pasp 2:1;
		// matrix mirrors X: a=-1 d=1, tx=10.
		matB := [9]uint32{negAff(), 0, 0, 0, aff(1), 0, aff(10), 0, wPersp}
		dataB, _, _ := buildFile(trakBox(3, matB, avc1Box(4, 2, paspBox(2, 1))))
		rB, _ := open(dataB)
		gB, err := rB.QueryDisplayGeometry(3, 1)
		c.Check(err == nil, "fixture B query failed: %v", err)
		if err == nil {
			c.Check(gB.CropSource == atom.CropDefault, "fixture B crop source = %v, want default", gB.CropSource)
			// X = -x + 10, Y = y; coded TL lands on the screen RIGHT side.
			wantB := [4][4]int64{{10, 1, 0, 1}, {2, 1, 0, 1}, {2, 1, 2, 1}, {10, 1, 2, 1}}
			for i, w := range wantB {
				checkCorner(i, gB.Corners[i], w[0], w[1], w[2], w[3])
			}
			// A naive width/height swap would keep TL left of TR; mirroring reverses it.
			c.Check(gB.Corners[0].X.Cmp(gB.Corners[1].X) > 0, "fixture B mirror lost: TL.X=%s must exceed TR.X=%s", ratString(gB.Corners[0].X), ratString(gB.Corners[1].X))
			c.Check(ratEq(gB.Bounds.Left, 2, 1) && ratEq(gB.Bounds.Right, 10, 1), "fixture B bounds X = %s..%s", ratString(gB.Bounds.Left), ratString(gB.Bounds.Right))
		}

		// ============ Fixture C: all defaults (no clap, no pasp), identity matrix ============
		matC := [9]uint32{aff(1), 0, 0, 0, aff(1), 0, 0, 0, wPersp}
		dataC, _, _ := buildFile(trakBox(11, matC, avc1Box(6, 4)))
		rC, _ := open(dataC)
		gC, err := rC.QueryDisplayGeometry(11, 1)
		c.Check(err == nil, "fixture C query failed: %v", err)
		if err == nil {
			c.Check(gC.CropSource == atom.CropDefault, "fixture C crop source = %v, want default", gC.CropSource)
			c.Check(gC.PixelAspectSource == atom.SourceDefault, "fixture C pasp source = %v, want default", gC.PixelAspectSource)
			c.Check(gC.PixelAspectHSpacing == 1 && gC.PixelAspectVSpacing == 1, "fixture C default pasp = %d:%d, want 1:1", gC.PixelAspectHSpacing, gC.PixelAspectVSpacing)
			wantC := [4][4]int64{{0, 1, 0, 1}, {6, 1, 0, 1}, {6, 1, 4, 1}, {0, 1, 4, 1}}
			for i, w := range wantC {
				checkCorner(i, gC.Corners[i], w[0], w[1], w[2], w[3])
			}
		}

		// ============ Fixture D: description-index selection (two avc1 entries) ============
		dataD, _, _ := buildFile(trakBox(21, matC, avc1Box(4, 6), avc1Box(8, 8)))
		rD, _ := open(dataD)
		gD1, err := rD.QueryDisplayGeometry(21, 1)
		c.Check(err == nil, "fixture D desc 1 failed: %v", err)
		c.Check(err == nil && gD1.CodedWidth == 4 && gD1.CodedHeight == 6, "fixture D desc 1 size = %dx%d, want 4x6", gD1.CodedWidth, gD1.CodedHeight)
		gD2, err := rD.QueryDisplayGeometry(21, 2)
		c.Check(err == nil, "fixture D desc 2 failed: %v", err)
		c.Check(err == nil && gD2.CodedWidth == 8 && gD2.CodedHeight == 8, "fixture D desc 2 size = %dx%d, want 8x8", gD2.CodedWidth, gD2.CodedHeight)
		_, err = rD.QueryDisplayGeometry(21, 3)
		c.Check(err != nil && strings.Contains(err.Error(), "track 21"), "fixture D out-of-range desc must error with track position, got %v", err)

		// ============ Fixture E: rejection cases ============
		// E1: perspective component u != 0 (2.30 term).
		badPersp := matC
		badPersp[2] = 1 << 20
		dataE1, _, _ := buildFile(trakBox(31, badPersp, avc1Box(4, 4)))
		rE1, _ := open(dataE1)
		_, err = rE1.QueryDisplayGeometry(31, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "perspective") && strings.Contains(err.Error(), "track 31"), "perspective matrix must name track and be rejected, got %v", err)

		// E2: singular linear part (determinant zero).
		badSingular := [9]uint32{0, 0, 0, 0, 0, 0, aff(1), aff(1), wPersp}
		dataE2, _, _ := buildFile(trakBox(32, badSingular, avc1Box(4, 4)))
		rE2, _ := open(dataE2)
		_, err = rE2.QueryDisplayGeometry(32, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "not invertible") && strings.Contains(err.Error(), "track 32"), "singular matrix must be rejected, got %v", err)

		// E3: illegal clap denominator (zero).
		badDen := clapBox([8]int32{2, 0, 2, 1, 0, 1, 0, 1})
		dataE3, _, _ := buildFile(trakBox(33, matC, avc1Box(4, 4, badDen)))
		rE3, _ := open(dataE3)
		_, err = rE3.QueryDisplayGeometry(33, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "denominator") && strings.Contains(err.Error(), "description 1"), "zero clap denominator must name description and be rejected, got %v", err)

		// E4: clap crop extends outside the coded frame.
		badCrop := clapBox([8]int32{10, 1, 10, 1, 0, 1, 0, 1})
		dataE4, _, _ := buildFile(trakBox(34, matC, avc1Box(4, 4, badCrop)))
		rE4, _ := open(dataE4)
		_, err = rE4.QueryDisplayGeometry(34, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "outside coded frame") && strings.Contains(err.Error(), "track 34"), "out-of-frame clap must be rejected, got %v", err)

		// E5: unknown track id.
		_, err = rC.QueryDisplayGeometry(999, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "track 999"), "missing track must be reported by id, got %v", err)
	})
}

func ratString(p *big.Rat) string {
	if p == nil {
		return "<nil>"
	}
	return p.RatString()
}
