package mp4

import (
	"encoding/binary"
	"math/big"
	"strings"
	"testing"

	"github.com/alfg/mp4/task_support/taskcheck"
)

// readRange records one ReadAt call.
type readRange struct {
	off, n int64
}

// trackingReader wraps a ReaderAt and records every read range.
type trackingReader struct {
	data  []byte
	reads []readRange
}

func (t *trackingReader) ReadAt(p []byte, off int64) (int, error) {
	t.reads = append(t.reads, readRange{off: off, n: int64(len(p))})
	end := off + int64(len(p))
	if end > int64(len(t.data)) {
		end = int64(len(t.data))
	}
	n := copy(p, t.data[off:end])
	return n, nil
}

func (t *trackingReader) reset() { t.reads = nil }

// maxReadEnd returns the highest byte offset touched after reset.
func (t *trackingReader) maxReadEnd() int64 {
	var max int64
	for _, r := range t.reads {
		if r.off+r.n > max {
			max = r.off + r.n
		}
	}
	return max
}

// boxBuilder assembles a minimal moov-only MP4 fixture.
type boxBuilder struct{}

func (boxBuilder) box(tag string, payload []byte) []byte {
	r := make([]byte, len(payload)+8)
	binary.BigEndian.PutUint32(r, uint32(len(r)))
	copy(r[4:], tag)
	copy(r[8:], payload)
	return r
}

// tkhd builds a version-0 track header body with the given matrix entries
// (raw 32-bit words in file order a,b,u,c,d,v,x,y,w).
func (b boxBuilder) tkhd(trackID uint32, matrix [9]uint32) []byte {
	tk := make([]byte, 84)
	binary.BigEndian.PutUint32(tk[12:], trackID)
	for i, v := range matrix {
		binary.BigEndian.PutUint32(tk[40+4*i:], v)
	}
	return b.box("tkhd", tk)
}

// avc1 builds an avc1 sample entry body with optional pasp/clap children.
func (b boxBuilder) avc1(w, h uint16, pasp *[2]uint32, clap *[8]int32) []byte {
	av := make([]byte, 78)
	binary.BigEndian.PutUint16(av[24:], w)
	binary.BigEndian.PutUint16(av[26:], h)
	if pasp != nil {
		p := make([]byte, 8)
		binary.BigEndian.PutUint32(p, pasp[0])
		binary.BigEndian.PutUint32(p[4:], pasp[1])
		av = append(av, b.box("pasp", p)...)
	}
	if clap != nil {
		c := make([]byte, 32)
		for i, v := range clap {
			binary.BigEndian.PutUint32(c[4*i:], uint32(v))
		}
		av = append(av, b.box("clap", c)...)
	}
	return b.box("avc1", av)
}

// stsd wraps sample entries with a count header.
func (b boxBuilder) stsd(entries ...[]byte) []byte {
	body := make([]byte, 8)
	binary.BigEndian.PutUint32(body[4:], uint32(len(entries)))
	for _, e := range entries {
		body = append(body, e...)
	}
	return b.box("stsd", body)
}

// moovFile builds moov > trak(tkhd, mdia>minf>stbl>stsd) for one track.
func (b boxBuilder) moovFile(tkhdPayload []byte, stsdPayload []byte) []byte {
	trak := b.box("trak", append(tkhdPayload,
		b.box("mdia", b.box("minf", b.box("stbl", stsdPayload)))...))
	return b.box("moov", trak)
}

func identityMatrix() [9]uint32 {
	return [9]uint32{1 << 16, 0, 0, 0, 1 << 16, 0, 0, 0, 1 << 30}
}

// neg1616 converts a signed 16.16 fixed-point value to its raw word.
func neg1616(v int32) uint32 { return uint32(v << 16) }

func ratEq(c *taskcheck.C, got *big.Rat, num, den int64, what string) {
	c.Check(got != nil && got.Cmp(big.NewRat(num, den)) == 0, "%s: got %v want %d/%d", what, got, num, den)
}

func TestTaskRegression(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		bb := boxBuilder{}

		// Case 1: portrait clip, non-square pixels (2:1), offset clap crop,
		// 90-degree track rotation. Coded 8x6, crop [5/2,13/2]x[1,4],
		// display crop 5x3, rotated screen quad 3 wide x 5 tall.
		tk := bb.tkhd(11, [9]uint32{0, 1 << 16, 0, neg1616(-1), 0, 0, 10 << 16, 2 << 16, 1 << 30})
		pasp := [2]uint32{2, 1}
		clap := [8]int32{4, 1, 3, 1, 1, 2, -1, 2}
		data := bb.moovFile(tk, bb.stsd(bb.avc1(8, 6, &pasp, &clap)))
		tr := &trackingReader{data: data}
		r, err := OpenFromReader(tr, int64(len(data)))
		c.Check(err == nil, "open portrait fixture: %v", err)
		tr.reset()
		g, err := r.QueryDisplayGeometry(11, 1)
		c.Check(err == nil, "portrait query: %v", err)
		if err == nil {
			// Hand-computed crop: center (4+1/2, 3-1/2), size 4x3.
			ratEq(c, g.Crop.Left, 5, 2, "crop left")
			ratEq(c, g.Crop.Top, 1, 1, "crop top")
			ratEq(c, g.Crop.Right, 13, 2, "crop right")
			ratEq(c, g.Crop.Bottom, 4, 1, "crop bottom")
			c.Check(g.CropFromClap, "crop should come from clap")
			c.Check(g.PaspFromBox, "par should come from pasp")
			c.Check(g.MatrixFromTkhd, "matrix should come from tkhd")
			// Corners: x scaled by 2:1 pasp at half strength (clap present),
			// then (x,y) -> (10-y, x+2).
			want := [4][2][2]int64{
				{{9, 1}, {9, 2}},
				{{9, 1}, {17, 2}},
				{{6, 1}, {17, 2}},
				{{6, 1}, {9, 2}},
			}
			for i, w := range want {
				ratEq(c, g.Corners[i].X, w[0][0], w[0][1], "portrait corner x")
				ratEq(c, g.Corners[i].Y, w[1][0], w[1][1], "portrait corner y")
			}
			ratEq(c, g.Bounds.Left, 6, 1, "bounds left")
			ratEq(c, g.Bounds.Top, 9, 2, "bounds top")
			ratEq(c, g.Bounds.Right, 9, 1, "bounds right")
			ratEq(c, g.Bounds.Bottom, 17, 2, "bounds bottom")
		}
		// The query must not read past the moov box (no mdat access).
		c.Check(tr.maxReadEnd() <= int64(len(data)), "query read past moov: %d > %d", tr.maxReadEnd(), len(data))

		// Case 2: horizontal mirror. Crop corners keep their coded-domain
		// order; the mirror maps coded TL to screen x=8, not a width swap.
		tk = bb.tkhd(12, [9]uint32{neg1616(-1), 0, 0, 0, 1 << 16, 0, 8 << 16, 0, 1 << 30})
		data = bb.moovFile(tk, bb.stsd(bb.avc1(8, 6, nil, nil)))
		r, err = OpenFromBytes(data)
		c.Check(err == nil, "open mirror fixture: %v", err)
		g, err = r.QueryDisplayGeometry(12, 1)
		c.Check(err == nil, "mirror query: %v", err)
		if err == nil {
			want := [4][2][2]int64{
				{{8, 1}, {0, 1}},
				{{0, 1}, {0, 1}},
				{{0, 1}, {6, 1}},
				{{8, 1}, {6, 1}},
			}
			for i, w := range want {
				ratEq(c, g.Corners[i].X, w[0][0], w[0][1], "mirror corner x")
				ratEq(c, g.Corners[i].Y, w[1][0], w[1][1], "mirror corner y")
			}
			ratEq(c, g.Bounds.Left, 0, 1, "mirror bounds left")
			ratEq(c, g.Bounds.Right, 8, 1, "mirror bounds right")
			c.Check(!g.CropFromClap, "mirror crop should be the default full frame")
		}

		// Case 3: defaults. No pasp, no clap, identity matrix: square pixels,
		// full coded frame, corners equal coded corners.
		tk = bb.tkhd(13, identityMatrix())
		data = bb.moovFile(tk, bb.stsd(bb.avc1(8, 6, nil, nil)))
		r, err = OpenFromBytes(data)
		c.Check(err == nil, "open default fixture: %v", err)
		g, err = r.QueryDisplayGeometry(13, 1)
		c.Check(err == nil, "default query: %v", err)
		if err == nil {
			c.Check(!g.PaspFromBox, "default par should be flagged as default")
			c.Check(!g.CropFromClap, "default crop should be flagged as default")
			want := [4][2][2]int64{
				{{0, 1}, {0, 1}},
				{{8, 1}, {0, 1}},
				{{8, 1}, {6, 1}},
				{{0, 1}, {6, 1}},
			}
			for i, w := range want {
				ratEq(c, g.Corners[i].X, w[0][0], w[0][1], "default corner x")
				ratEq(c, g.Corners[i].Y, w[1][0], w[1][1], "default corner y")
			}
			ratEq(c, g.Crop.Right, 8, 1, "default crop right")
			ratEq(c, g.Bounds.Bottom, 6, 1, "default bounds bottom")
		}

		// Case 4: rejection. A clap crop that spills outside the coded frame
		// must be refused, and the error must name the track and description.
		badClap := [8]int32{20, 1, 3, 1, 0, 1, 0, 1} // 20 wide on an 8-wide frame
		tk = bb.tkhd(14, identityMatrix())
		data = bb.moovFile(tk, bb.stsd(bb.avc1(8, 6, nil, &badClap)))
		r, err = OpenFromBytes(data)
		c.Check(err == nil, "open reject fixture: %v", err)
		_, err = r.QueryDisplayGeometry(14, 1)
		c.Check(err != nil, "out-of-frame clap must be rejected")
		if err != nil {
			c.Check(strings.Contains(err.Error(), "track 14"), "error should name the track: %v", err)
			c.Check(strings.Contains(err.Error(), "description 1"), "error should name the description: %v", err)
		}

		// Rejections of a bad pasp denominator and a perspective matrix.
		badPasp := [2]uint32{2, 0}
		data = bb.moovFile(bb.tkhd(15, identityMatrix()), bb.stsd(bb.avc1(8, 6, &badPasp, nil)))
		r, err = OpenFromBytes(data)
		c.Check(err == nil, "open bad pasp fixture: %v", err)
		_, err = r.QueryDisplayGeometry(15, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "track 15"), "zero pasp denominator rejected: %v", err)

		persp := identityMatrix()
		persp[2] = 1 << 20 // u != 0
		data = bb.moovFile(bb.tkhd(16, persp), bb.stsd(bb.avc1(8, 6, nil, nil)))
		r, err = OpenFromBytes(data)
		c.Check(err == nil, "open perspective fixture: %v", err)
		_, err = r.QueryDisplayGeometry(16, 1)
		c.Check(err != nil && strings.Contains(err.Error(), "track 16"), "perspective matrix rejected: %v", err)

		// Old entry points and fields keep working on the same fixtures.
		c.Check(r.Moov != nil && len(r.Moov.Traks) == 1, "moov/trak still parsed")
		c.Check(r.Moov.Traks[0].Tkhd.TrackID == 16, "tkhd track id still parsed")
	})
}
