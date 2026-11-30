package mp4

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"math/big"
	"strings"
	"testing"

	"github.com/alfg/mp4/atom"
	"github.com/alfg/mp4/task_support/taskcheck"
)

// readRange records one ReaderAt.ReadAt call.
type readRange struct {
	off int64
	n   int64
}

// recordingReaderAt wraps a ReaderAt and records every read span.
type recordingReaderAt struct {
	r      *bytes.Reader
	ranges []readRange
}

func (rr *recordingReaderAt) ReadAt(p []byte, off int64) (int, error) {
	rr.ranges = append(rr.ranges, readRange{off: off, n: int64(len(p))})
	return rr.r.ReadAt(p, off)
}

// box wraps payload in an MP4 box header.
func box(tag string, payload []byte) []byte {
	out := make([]byte, len(payload)+8)
	binary.BigEndian.PutUint32(out, uint32(len(out)))
	copy(out[4:], tag)
	copy(out[8:], payload)
	return out
}

func put1616(b []byte, off int, v int64) {
	binary.BigEndian.PutUint32(b[off:], uint32(v*(1<<16)))
}

func put230(b []byte, off int, v int64) {
	binary.BigEndian.PutUint32(b[off:], uint32(v*(1<<30)))
}

// matrix36 builds a 36-byte tkhd matrix from 16.16 affine entries and 2.30
// perspective entries.
func matrix36(a, b, c, d, tx, ty int64, u, v int64, w int64) []byte {
	m := make([]byte, 36)
	put1616(m, 0, a)
	put1616(m, 4, b)
	put230(m, 8, u)
	put1616(m, 12, c)
	put1616(m, 16, d)
	put230(m, 20, v)
	put1616(m, 24, tx)
	put1616(m, 28, ty)
	put230(m, 32, w)
	return m
}

// tkhd builds an 84-byte version-0 tkhd payload.
func tkhd(trackID uint32, matrix []byte, width, height uint32) []byte {
	tk := make([]byte, 84)
	binary.BigEndian.PutUint32(tk[12:], trackID)
	copy(tk[40:76], matrix)
	binary.BigEndian.PutUint32(tk[76:], width)
	binary.BigEndian.PutUint32(tk[80:], height)
	return tk
}

// avc1 builds a 78-byte visual sample entry plus extension boxes.
func avc1(width, height uint16, extensions ...[]byte) []byte {
	av := make([]byte, 78)
	binary.BigEndian.PutUint16(av[24:], width)
	binary.BigEndian.PutUint16(av[26:], height)
	for _, ext := range extensions {
		av = append(av, ext...)
	}
	return av
}

func paspBox(hSpacing, vSpacing uint32) []byte {
	p := make([]byte, 8)
	binary.BigEndian.PutUint32(p[0:], hSpacing)
	binary.BigEndian.PutUint32(p[4:], vSpacing)
	return box("pasp", p)
}

// clapBox builds a clap box from four signed rationals.
func clapBox(cwN, cwD, chN, chD, hoN, hoD, voN, voD int32) []byte {
	p := make([]byte, 32)
	vals := []int32{cwN, cwD, chN, chD, hoN, hoD, voN, voD}
	for i, v := range vals {
		binary.BigEndian.PutUint32(p[4*i:], uint32(v))
	}
	return box("clap", p)
}

// stsdBox wraps sample entry boxes in a version-0 stsd.
func stsdBox(entries ...[]byte) []byte {
	head := make([]byte, 8)
	binary.BigEndian.PutUint32(head[4:], uint32(len(entries)))
	payload := head
	for _, e := range entries {
		payload = append(payload, e...)
	}
	return box("stsd", payload)
}

// movie builds a moov box with one video track carrying the given tkhd and
// stsd payloads.
func movie(tk []byte, stsd []byte) []byte {
	trak := box("trak", append(
		box("tkhd", tk),
		box("mdia", box("minf", box("stbl", stsd)))...))
	return box("moov", trak)
}

// fileWithMdat returns a full byte stream with an ftyp, the given moov and an
// mdat carrying a non-trivial garbage payload, plus the mdat body interval
// [bodyStart, bodyEnd).
func fileWithMdat(moov []byte) (data []byte, bodyStart, bodyEnd int64) {
	ftyp := box("ftyp", []byte("isom"))
	mdatPayload := make([]byte, 257)
	for i := range mdatPayload {
		mdatPayload[i] = byte(i*7 + 3)
	}
	mdat := box("mdat", mdatPayload)
	data = append(append(append([]byte{}, ftyp...), moov...), mdat...)
	mdatStart := int64(len(ftyp) + len(moov))
	bodyStart = mdatStart + 8
	bodyEnd = mdatStart + int64(len(mdat))
	return data, bodyStart, bodyEnd
}

// fileData returns a full byte stream with an ftyp, the given moov and an
// mdat payload, when the mdat offsets are irrelevant.
func fileData(moov []byte) []byte {
	data, _, _ := fileWithMdat(moov)
	return data
}

func rat(no, de int64) *big.Rat { return big.NewRat(no, de) }

func ratEqual(got, want *big.Rat) bool {
	return got != nil && want != nil && got.Cmp(want) == 0
}

func TestTaskRegression(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// ---- Fixture A: vertical non-square-pixel clip with an offset crop,
		// placed by a 90-degree rotation + translation matrix.
		//
		// Encoded frame: 6 wide x 10 tall; pasp hSpacing/vSpacing = 2/1, so
		// horizontal encoded coordinates are doubled.
		// clap: clean 4x6, offsets (+1/2, -1/2) relative to the encoded
		// center (3, 5), giving crop center (7/2, 9/2):
		//   X0 = 3/2, X1 = 11/2, Y0 = 3/2, Y1 = 15/2.
		// Matrix a=0 b=1 c=-1 d=0 tx=20 ty=30 maps (x,y) -> (20-y, x+30).
		clapA := clapBox(4, 1, 6, 1, 1, 2, -1, 2)
		avcA := avc1(6, 10, paspBox(2, 1), clapA)
		matA := matrix36(0, 1, -1, 0, 20, 30, 0, 0, 1)
		tkA := tkhd(7, matA, 0, 0)
		dataA, mdatBodyStart, mdatBodyEnd := fileWithMdat(movie(tkA, stsdBox(box("avc1", avcA))))

		rec := &recordingReaderAt{r: bytes.NewReader(dataA)}
		r, err := OpenFromReader(rec, int64(len(dataA)))
		c.Check(err == nil, "fixture A parse: %v", err)
		c.Check(r != nil && r.Moov != nil && len(r.Moov.Traks) == 1, "fixture A has one track")

		// Reset the read log so the recorded spans belong to the query alone.
		rec.ranges = nil
		g, err := r.QueryDisplayGeometry(7, 1)
		c.Check(err == nil, "fixture A query: %v", err)

		// The query must never read mdat payload bytes.
		c.Check(len(rec.ranges) > 0, "fixture A query performed metadata reads")
		touchedMdatBody := false
		for _, rr := range rec.ranges {
			if rr.off < mdatBodyEnd && rr.off+rr.n > mdatBodyStart {
				touchedMdatBody = true
			}
		}
		c.Check(!touchedMdatBody, "query must not read mdat body; ranges=%v", rec.ranges)
		t.Logf("fixture A query read ranges: %v", rec.ranges)

		// Crop in encoded pixel coordinates, exact rationals.
		c.Check(ratEqual(g.Crop.X0, rat(3, 2)), "crop X0 got %s want 3/2", g.Crop.X0)
		c.Check(ratEqual(g.Crop.Y0, rat(3, 2)), "crop Y0 got %s want 3/2", g.Crop.Y0)
		c.Check(ratEqual(g.Crop.X1, rat(11, 2)), "crop X1 got %s want 11/2", g.Crop.X1)
		c.Check(ratEqual(g.Crop.Y1, rat(15, 2)), "crop Y1 got %s want 15/2", g.Crop.Y1)
		c.Check(g.CropSource == atom.SourceMetadata, "crop source got %v want metadata", g.CropSource)
		c.Check(ratEqual(g.PixelAspectH, rat(2, 1)) && ratEqual(g.PixelAspectV, rat(1, 1)),
			"pasp got %s/%s want 2/1", g.PixelAspectH, g.PixelAspectV)
		c.Check(g.PixelAspectSource == atom.SourceMetadata, "pasp source got %v want metadata",
			g.PixelAspectSource)

		// Hand-computed screen corners, encoded order TL, TR, BR, BL:
		// TL (3, 3/2)   -> (37/2, 33)
		// TR (11, 3/2)  -> (37/2, 41)
		// BR (11, 15/2) -> (25/2, 41)
		// BL (3, 15/2)  -> (25/2, 33)
		wantCornersA := [4][2]*big.Rat{
			{rat(37, 2), rat(33, 1)},
			{rat(37, 2), rat(41, 1)},
			{rat(25, 2), rat(41, 1)},
			{rat(25, 2), rat(33, 1)},
		}
		for i, want := range wantCornersA {
			c.Check(ratEqual(g.Corners[i].X, want[0]) && ratEqual(g.Corners[i].Y, want[1]),
				"fixture A corner %d got (%s,%s) want (%s,%s)",
				i, g.Corners[i].X, g.Corners[i].Y, want[0], want[1])
		}
		// Bounding box derived from the same four corners.
		c.Check(ratEqual(g.Bounds.X0, rat(25, 2)), "bounds X0 got %s want 25/2", g.Bounds.X0)
		c.Check(ratEqual(g.Bounds.Y0, rat(33, 1)), "bounds Y0 got %s want 33", g.Bounds.Y0)
		c.Check(ratEqual(g.Bounds.X1, rat(37, 2)), "bounds X1 got %s want 37/2", g.Bounds.X1)
		c.Check(ratEqual(g.Bounds.Y1, rat(41, 1)), "bounds Y1 got %s want 41", g.Bounds.Y1)

		// Legacy fields and old reader access paths keep working.
		trak := r.Moov.Traks[0]
		c.Check(trak.Tkhd.TrackID == 7, "legacy tkhd track id")
		c.Check(trak.Mdia.Minf.Stbl.Stsd.Avc1 != nil, "legacy stsd.Avc1 still populated")
		c.Check(len(trak.Mdia.Minf.Stbl.Stsd.Entries) == 1, "stsd exposes one entry")

		// ---- Fixture B: horizontal mirror. The encoded TL corner must map
		// to the screen top-right; the ordered corner mapping is preserved
		// rather than reduced to a width/height swap.
		matB := matrix36(-1, 0, 0, 1, 50, 0, 0, 0, 1)
		tkB := tkhd(8, matB, 0, 0)
		dataB, _, _ := fileWithMdat(movie(tkB, stsdBox(box("avc1", avc1(4, 4)))))
		recB := &recordingReaderAt{r: bytes.NewReader(dataB)}
		rB, err := OpenFromReader(recB, int64(len(dataB)))
		c.Check(err == nil, "fixture B parse: %v", err)
		gB, err := rB.QueryDisplayGeometry(8, 1)
		c.Check(err == nil, "fixture B query: %v", err)
		wantB := [4][2]*big.Rat{
			{rat(50, 1), rat(0, 1)}, // encoded TL -> screen top-right
			{rat(46, 1), rat(0, 1)}, // encoded TR -> screen top-left
			{rat(46, 1), rat(4, 1)}, // encoded BR -> screen bottom-left
			{rat(50, 1), rat(4, 1)}, // encoded BL -> screen bottom-right
		}
		for i, want := range wantB {
			c.Check(ratEqual(gB.Corners[i].X, want[0]) && ratEqual(gB.Corners[i].Y, want[1]),
				"fixture B corner %d got (%s,%s) want (%s,%s)",
				i, gB.Corners[i].X, gB.Corners[i].Y, want[0], want[1])
		}
		// Mirror signature: the first two corners keep one horizontal edge,
		// but their X order is reversed.
		c.Check(gB.Corners[0].X.Cmp(gB.Corners[1].X) > 0,
			"mirror reverses top-edge X order: %s vs %s", gB.Corners[0].X, gB.Corners[1].X)
		c.Check(ratEqual(gB.Corners[0].Y, gB.Corners[1].Y), "mirror keeps top edge horizontal")
		c.Check(ratEqual(gB.Bounds.Width(), rat(4, 1)) && ratEqual(gB.Bounds.Height(), rat(4, 1)),
			"mirror bounds size got %s x %s want 4 x 4", gB.Bounds.Width(), gB.Bounds.Height())
		c.Check(ratEqual(gB.Bounds.X0, rat(46, 1)) && ratEqual(gB.Bounds.X1, rat(50, 1)),
			"mirror bounds span got [%s,%s]", gB.Bounds.X0, gB.Bounds.X1)

		// ---- Fixture C: no clap and no pasp -> full encoded frame, square
		// pixels, identity placement, all sourced from defaults.
		tkC := tkhd(9, matrix36(1, 0, 0, 1, 0, 0, 0, 0, 1), 0, 0)
		dataC, mdatCStart, mdatCEnd := fileWithMdat(movie(tkC, stsdBox(box("avc1", avc1(8, 6)))))
		recC := &recordingReaderAt{r: bytes.NewReader(dataC)}
		rC, err := OpenFromReader(recC, int64(len(dataC)))
		c.Check(err == nil, "fixture C parse: %v", err)
		recC.ranges = nil
		gC, err := rC.QueryDisplayGeometry(9, 1)
		c.Check(err == nil, "fixture C query: %v", err)
		touchedMdatC := false
		for _, rr := range recC.ranges {
			if rr.off < mdatCEnd && rr.off+rr.n > mdatCStart {
				touchedMdatC = true
			}
		}
		c.Check(!touchedMdatC, "default fixture query must not read mdat body; ranges=%v", recC.ranges)
		c.Check(ratEqual(gC.Crop.X0, rat(0, 1)) && ratEqual(gC.Crop.Y0, rat(0, 1)) &&
			ratEqual(gC.Crop.X1, rat(8, 1)) && ratEqual(gC.Crop.Y1, rat(6, 1)),
			"default crop got %s", fmt.Sprintf("[%s,%s]-[%s,%s]", gC.Crop.X0, gC.Crop.Y0, gC.Crop.X1, gC.Crop.Y1))
		c.Check(gC.CropSource == atom.SourceDefault, "default crop source got %v", gC.CropSource)
		c.Check(ratEqual(gC.PixelAspectH, rat(1, 1)) && ratEqual(gC.PixelAspectV, rat(1, 1)),
			"default pasp got %s/%s", gC.PixelAspectH, gC.PixelAspectV)
		c.Check(gC.PixelAspectSource == atom.SourceDefault, "default pasp source got %v", gC.PixelAspectSource)
		wantC := [4][2]*big.Rat{
			{rat(0, 1), rat(0, 1)},
			{rat(8, 1), rat(0, 1)},
			{rat(8, 1), rat(6, 1)},
			{rat(0, 1), rat(6, 1)},
		}
		for i, want := range wantC {
			c.Check(ratEqual(gC.Corners[i].X, want[0]) && ratEqual(gC.Corners[i].Y, want[1]),
				"fixture C corner %d got (%s,%s)", i, gC.Corners[i].X, gC.Corners[i].Y)
		}
		c.Check(ratEqual(gC.Bounds.X0, gC.Crop.X0) && ratEqual(gC.Bounds.Y1, gC.Crop.Y1),
			"identity bounds match crop")

		// ---- Fixture E: pasp factor rules through the public API.
		// E1: the compact 3:2 half-pixel word (h=3,v=1) applies a 3/2
		// horizontal factor while the stored H/V words stay 3 and 1.
		tkE := tkhd(10, matrix36(1, 0, 0, 1, 0, 0, 0, 0, 1), 0, 0)
		rE1, err := OpenFromBytes(fileData(movie(tkE, stsdBox(box("avc1", avc1(4, 4, paspBox(3, 1)))))))
		c.Check(err == nil, "fixture E1 parse: %v", err)
		gE1, err := rE1.QueryDisplayGeometry(10, 1)
		c.Check(err == nil, "fixture E1 query: %v", err)
		c.Check(ratEqual(gE1.PixelAspectH, rat(3, 1)) && ratEqual(gE1.PixelAspectV, rat(1, 1)),
			"E1 stored pasp words got %s/%s want 3/1", gE1.PixelAspectH, gE1.PixelAspectV)
		wantE1 := [4][2]*big.Rat{
			{rat(0, 1), rat(0, 1)},
			{rat(6, 1), rat(0, 1)}, // 4 encoded units * 3/2
			{rat(6, 1), rat(4, 1)},
			{rat(0, 1), rat(4, 1)},
		}
		for i, want := range wantE1 {
			c.Check(ratEqual(gE1.Corners[i].X, want[0]) && ratEqual(gE1.Corners[i].Y, want[1]),
				"fixture E1 corner %d got (%s,%s) want (%s,%s)",
				i, gE1.Corners[i].X, gE1.Corners[i].Y, want[0], want[1])
		}
		c.Check(ratEqual(gE1.Bounds.X1, rat(6, 1)), "E1 bounds X1 got %s want 6", gE1.Bounds.X1)

		// E2: an ordinary reduced ratio (4,3) is applied verbatim as 4/3.
		rE2, err := OpenFromBytes(fileData(movie(tkE, stsdBox(box("avc1", avc1(3, 6, paspBox(4, 3)))))))
		c.Check(err == nil, "fixture E2 parse: %v", err)
		gE2, err := rE2.QueryDisplayGeometry(10, 1)
		c.Check(err == nil, "fixture E2 query: %v", err)
		c.Check(ratEqual(gE2.Corners[1].X, rat(4, 1)),
			"E2 TR x got %s want 4 (3 * 4/3)", gE2.Corners[1].X)
		c.Check(ratEqual(gE2.Corners[2].Y, rat(6, 1)), "E2 BR y got %s want 6", gE2.Corners[2].Y)

		// ---- Fixture D: rejection cases. Every error must name the track
		// and, where relevant, the description position.
		// D1: clap aperture wider than the encoded frame.
		badClap := clapBox(100, 1, 6, 1, 0, 1, 0, 1)
		dataD1, _, _ := fileWithMdat(movie(tkA, stsdBox(box("avc1", avc1(6, 10, paspBox(2, 1), badClap)))))
		rD1, err := OpenFromBytes(dataD1)
		c.Check(err == nil, "fixture D1 parse: %v", err)
		_, err = rD1.QueryDisplayGeometry(7, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "track 7") &&
			strings.Contains(err.Error(), "description 1"),
			"out-of-frame clap rejected with position, got %v", err)

		// D2: perspective component u = 1.
		tkD2 := tkhd(7, matrix36(1, 0, 0, 1, 0, 0, 1, 0, 1), 0, 0)
		rD2, err := OpenFromBytes(fileData(movie(tkD2, stsdBox(box("avc1", avc1(6, 10))))))
		c.Check(err == nil, "fixture D2 parse: %v", err)
		_, err = rD2.QueryDisplayGeometry(7, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "perspective") &&
			strings.Contains(err.Error(), "track 7"),
			"perspective matrix rejected, got %v", err)

		// D3: zero clap denominator.
		zeroDen := clapBox(4, 0, 6, 1, 0, 1, 0, 1)
		rD3, err := OpenFromBytes(fileData(movie(tkA, stsdBox(box("avc1", avc1(6, 10, zeroDen))))))
		c.Check(err == nil, "fixture D3 parse: %v", err)
		_, err = rD3.QueryDisplayGeometry(7, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "denominator") &&
			strings.Contains(err.Error(), "description 1"),
			"zero clap denominator rejected, got %v", err)

		// D4: singular linear part.
		tkD4 := tkhd(7, matrix36(0, 0, 0, 0, 5, 6, 0, 0, 1), 0, 0)
		rD4, err := OpenFromBytes(fileData(movie(tkD4, stsdBox(box("avc1", avc1(6, 10))))))
		c.Check(err == nil, "fixture D4 parse: %v", err)
		_, err = rD4.QueryDisplayGeometry(7, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "invertible"),
			"singular matrix rejected, got %v", err)

		// D5: description index out of range.
		_, err = rD4.QueryDisplayGeometry(7, 2)
		c.Check(err != nil && strings.Contains(err.Error(), "description 2"),
			"missing description rejected, got %v", err)

		// D6: non-avc1 sample entry is not supported.
		entry := box("hev1", make([]byte, 78))
		rD6, err := OpenFromBytes(fileData(movie(tkA, stsdBox(entry))))
		c.Check(err == nil, "fixture D6 parse: %v", err)
		_, err = rD6.QueryDisplayGeometry(7, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "avc1") &&
			strings.Contains(err.Error(), "description 1"),
			"non-avc1 entry rejected, got %v", err)

		// D7: unknown track id is rejected.
		_, err = rD4.QueryDisplayGeometry(999, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "track 999"),
			"unknown track rejected, got %v", err)

		// D8: zero pasp vSpacing is an illegal denominator.
		rD8, err := OpenFromBytes(fileData(movie(tkA, stsdBox(box("avc1", avc1(6, 10, paspBox(1, 0)))))))
		c.Check(err == nil, "fixture D8 parse: %v", err)
		_, err = rD8.QueryDisplayGeometry(7, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "vSpacing") &&
			strings.Contains(err.Error(), "description 1"),
			"zero pasp denominator rejected, got %v", err)
	})
}
