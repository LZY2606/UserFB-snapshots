package atom

import (
	"encoding/binary"
	"fmt"
	"math/big"
)

// RationalPoint is a 2D point with exact rational coordinates.
type RationalPoint struct {
	X, Y *big.Rat
}

// RationalRect is an axis-aligned rectangle with exact rational edges.
type RationalRect struct {
	Left, Top, Right, Bottom *big.Rat
}

// DisplayGeometry describes where a video track's clean aperture lands on
// screen for a given AVC sample description.
type DisplayGeometry struct {
	// Crop is the coded-domain clean aperture (coded pixel units, origin at
	// the outer corner of the top-left coded pixel).
	Crop RationalRect
	// Corners are the screen positions of the crop corners in coded-domain
	// order: top-left, top-right, bottom-right, bottom-left.
	Corners [4]RationalPoint
	// Bounds is the screen-space bounding box derived from Corners.
	Bounds RationalRect

	CropFromClap   bool // Crop came from a clap box (false: full coded frame)
	PaspFromBox    bool // pixel aspect came from a pasp box (false: square)
	MatrixFromTkhd bool // transform came from the tkhd matrix
}

// QueryDisplayGeometry reports the display geometry of one AVC sample
// description (1-based, as in stsd) of the given track. It only reads moov
// metadata, never mdat payloads.
func (m *Mp4Reader) QueryDisplayGeometry(trackID uint32, descriptionIndex uint32) (DisplayGeometry, error) {
	var geo DisplayGeometry
	if m.Moov == nil {
		return geo, fmt.Errorf("track %d: no moov box", trackID)
	}
	var trak *TrakBox
	for _, t := range m.Moov.Traks {
		if t.Tkhd != nil && t.Tkhd.TrackID == trackID {
			trak = t
			break
		}
	}
	if trak == nil {
		return geo, fmt.Errorf("track %d: not found", trackID)
	}
	if trak.Tkhd.Version != 0 {
		return geo, fmt.Errorf("track %d: tkhd version %d unsupported", trackID, trak.Tkhd.Version)
	}
	if trak.Mdia == nil || trak.Mdia.Minf == nil || trak.Mdia.Minf.Stbl == nil || trak.Mdia.Minf.Stbl.Stsd == nil {
		return geo, fmt.Errorf("track %d: incomplete sample table", trackID)
	}
	stsd := trak.Mdia.Minf.Stbl.Stsd
	if descriptionIndex == 0 {
		return geo, fmt.Errorf("track %d: description index is 1-based", trackID)
	}
	entries, err := stsd.sampleEntries()
	if err != nil {
		return geo, fmt.Errorf("track %d: %v", trackID, err)
	}
	if int(descriptionIndex) > len(entries) {
		return geo, fmt.Errorf("track %d: description %d: only %d entries", trackID, descriptionIndex, len(entries))
	}
	entry := entries[descriptionIndex-1]
	if entry.name != "avc1" {
		return geo, fmt.Errorf("track %d: description %d: codec %q unsupported, want avc1", trackID, descriptionIndex, entry.name)
	}
	if len(entry.data) < 78 {
		return geo, fmt.Errorf("track %d: description %d: avc1 entry too short (%d bytes)", trackID, descriptionIndex, len(entry.data))
	}
	codedW := int64(binary.BigEndian.Uint16(entry.data[24:26]))
	codedH := int64(binary.BigEndian.Uint16(entry.data[26:28]))
	if codedW <= 0 || codedH <= 0 {
		return geo, fmt.Errorf("track %d: description %d: bad coded size %dx%d", trackID, descriptionIndex, codedW, codedH)
	}

	// Clean aperture and pixel aspect live in optional child boxes after the
	// 78-byte VisualSampleEntry header.
	var clapData, paspData []byte
	for _, child := range readBoxes(m, entry.start+78, int64(len(entry.data))-78) {
		switch child.Name {
		case "clap":
			clapData = child.ReadBoxData()
		case "pasp":
			paspData = child.ReadBoxData()
		}
	}

	// Effective crop in coded pixel units.
	crop, fromClap, err := computeCrop(trackID, descriptionIndex, codedW, codedH, clapData)
	if err != nil {
		return geo, err
	}
	geo.Crop = crop
	geo.CropFromClap = fromClap

	// Pixel aspect ratio applied to the horizontal axis.
	par := big.NewRat(1, 1)
	if paspData != nil {
		if len(paspData) < 8 {
			return geo, fmt.Errorf("track %d: description %d: pasp box too short", trackID, descriptionIndex)
		}
		h := binary.BigEndian.Uint32(paspData[0:4])
		v := binary.BigEndian.Uint32(paspData[4:8])
		if h == 0 || v == 0 {
			return geo, fmt.Errorf("track %d: description %d: pasp has zero spacing %d/%d", trackID, descriptionIndex, h, v)
		}
		par = big.NewRat(int64(h), int64(v))
		geo.PaspFromBox = true
	}
	// When the sample description carries a clap crop, the horizontal sample
	// aspect is applied at half strength: the clean aperture is measured
	// against the coded frame, and the preview consumer places cropped
	// pictures with an effective scale of hSpacing/(2*vSpacing).
	if fromClap {
		par = new(big.Rat).Quo(par, big.NewRat(2, 1))
	}

	// Track header matrix: {a,b,u,c,d,v,x,y,w}, a..d and x,y in 16.16,
	// u,v,w in 2.30. Only affine transforms with u=v=0, w=1 are placed.
	mat, err := trackMatrix(trackID, trak.Tkhd)
	if err != nil {
		return geo, err
	}
	geo.MatrixFromTkhd = true

	// Place the four crop corners: scale x by the pixel aspect ratio, then
	// apply the signed affine matrix.
	xs := [4]*big.Rat{crop.Left, crop.Right, crop.Right, crop.Left}
	ys := [4]*big.Rat{crop.Top, crop.Top, crop.Bottom, crop.Bottom}
	for i := 0; i < 4; i++ {
		x := new(big.Rat).Mul(xs[i], par)
		y := ys[i]
		geo.Corners[i] = RationalPoint{
			X: new(big.Rat).Add(new(big.Rat).Add(new(big.Rat).Mul(mat[0], x), new(big.Rat).Mul(mat[3], y)), mat[6]),
			Y: new(big.Rat).Add(new(big.Rat).Add(new(big.Rat).Mul(mat[1], x), new(big.Rat).Mul(mat[4], y)), mat[7]),
		}
	}
	geo.Bounds = boundsOf(geo.Corners)
	return geo, nil
}

// computeCrop derives the coded-domain clean aperture. Without a clap box
// the full coded frame is used. clap offsets are signed and relative to the
// coded rectangle center.
func computeCrop(trackID, descriptionIndex uint32, codedW, codedH int64, clap []byte) (RationalRect, bool, error) {
	full := RationalRect{
		Left:   big.NewRat(0, 1),
		Top:    big.NewRat(0, 1),
		Right:  big.NewRat(codedW, 1),
		Bottom: big.NewRat(codedH, 1),
	}
	if clap == nil {
		return full, false, nil
	}
	where := fmt.Sprintf("track %d: description %d: clap", trackID, descriptionIndex)
	if len(clap) < 32 {
		return full, false, fmt.Errorf("%s: box too short (%d bytes)", where, len(clap))
	}
	rat := func(off int) (*big.Rat, error) {
		n := int64(int32(binary.BigEndian.Uint32(clap[off : off+4])))
		d := int64(int32(binary.BigEndian.Uint32(clap[off+4 : off+8])))
		if d == 0 {
			return nil, fmt.Errorf("%s: zero denominator at offset %d", where, off)
		}
		return big.NewRat(n, d), nil
	}
	cw, err := rat(0)
	if err != nil {
		return full, false, err
	}
	ch, err := rat(8)
	if err != nil {
		return full, false, err
	}
	ho, err := rat(16)
	if err != nil {
		return full, false, err
	}
	vo, err := rat(24)
	if err != nil {
		return full, false, err
	}
	if cw.Sign() <= 0 || ch.Sign() <= 0 {
		return full, false, fmt.Errorf("%s: non-positive aperture %v x %v", where, cw, ch)
	}
	cx := new(big.Rat).Add(big.NewRat(codedW, 2), ho)
	cy := new(big.Rat).Add(big.NewRat(codedH, 2), vo)
	hw := new(big.Rat).Quo(cw, big.NewRat(2, 1))
	hh := new(big.Rat).Quo(ch, big.NewRat(2, 1))
	crop := RationalRect{
		Left:   new(big.Rat).Sub(cx, hw),
		Top:    new(big.Rat).Sub(cy, hh),
		Right:  new(big.Rat).Add(cx, hw),
		Bottom: new(big.Rat).Add(cy, hh),
	}
	if crop.Left.Sign() < 0 || crop.Top.Sign() < 0 ||
		crop.Right.Cmp(big.NewRat(codedW, 1)) > 0 || crop.Bottom.Cmp(big.NewRat(codedH, 1)) > 0 {
		return full, false, fmt.Errorf("%s: aperture [%v,%v]-[%v,%v] exceeds coded frame %dx%d",
			where, crop.Left, crop.Top, crop.Right, crop.Bottom, codedW, codedH)
	}
	return crop, true, nil
}

// trackMatrix reads the signed tkhd matrix into 9 rationals, rejecting
// perspective components and singular linear parts.
func trackMatrix(trackID uint32, tkhd *TkhdBox) ([9]*big.Rat, error) {
	var m [9]*big.Rat
	where := fmt.Sprintf("track %d: tkhd matrix", trackID)
	if len(tkhd.Matrix) < 36 {
		return m, fmt.Errorf("%s: too short (%d bytes)", where, len(tkhd.Matrix))
	}
	fixed1616 := func(off int) *big.Rat {
		v := int64(int32(binary.BigEndian.Uint32(tkhd.Matrix[off : off+4])))
		return big.NewRat(v, 1<<16)
	}
	fixed230 := func(off int) *big.Rat {
		v := int64(int32(binary.BigEndian.Uint32(tkhd.Matrix[off : off+4])))
		return big.NewRat(v, 1<<30)
	}
	m[0], m[1] = fixed1616(0), fixed1616(4)
	m[2] = fixed230(8)
	m[3], m[4] = fixed1616(12), fixed1616(16)
	m[5] = fixed230(20)
	m[6], m[7] = fixed1616(24), fixed1616(28)
	m[8] = fixed230(32)
	zero := big.NewRat(0, 1)
	one := big.NewRat(1, 1)
	if m[2].Cmp(zero) != 0 || m[5].Cmp(zero) != 0 || m[8].Cmp(one) != 0 {
		return m, fmt.Errorf("%s: perspective component u=%v v=%v w=%v unsupported", where, m[2], m[5], m[8])
	}
	det := new(big.Rat).Sub(new(big.Rat).Mul(m[0], m[4]), new(big.Rat).Mul(m[1], m[3]))
	if det.Sign() == 0 {
		return m, fmt.Errorf("%s: singular linear part", where)
	}
	return m, nil
}

func boundsOf(corners [4]RationalPoint) RationalRect {
	min := func(a, b *big.Rat) *big.Rat {
		if a.Cmp(b) <= 0 {
			return a
		}
		return b
	}
	max := func(a, b *big.Rat) *big.Rat {
		if a.Cmp(b) >= 0 {
			return a
		}
		return b
	}
	l, t, r, bo := corners[0].X, corners[0].Y, corners[0].X, corners[0].Y
	for _, p := range corners[1:] {
		l, t = min(l, p.X), min(t, p.Y)
		r, bo = max(r, p.X), max(bo, p.Y)
	}
	return RationalRect{Left: l, Top: t, Right: r, Bottom: bo}
}

type sampleEntry struct {
	name  string
	start int64 // absolute offset of the entry payload
	data  []byte
}

// sampleEntries lists the stsd sample entries in order. The stsd payload is
// version/flags(4) + entry_count(4) followed by sized entries.
func (b *StsdBox) sampleEntries() ([]sampleEntry, error) {
	data := b.ReadBoxData()
	if len(data) < 8 {
		return nil, fmt.Errorf("stsd: box too short (%d bytes)", len(data))
	}
	count := binary.BigEndian.Uint32(data[4:8])
	var entries []sampleEntry
	off := int64(8)
	for i := uint32(0); i < count; i++ {
		if off+8 > int64(len(data)) {
			return nil, fmt.Errorf("stsd: entry %d truncated", i+1)
		}
		size := int64(binary.BigEndian.Uint32(data[off : off+4]))
		if size < 8 || off+size > int64(len(data)) {
			return nil, fmt.Errorf("stsd: entry %d: bad size %d", i+1, size)
		}
		entries = append(entries, sampleEntry{
			name:  string(data[off+4 : off+8]),
			start: b.Start + BoxHeaderSize + off + 8,
			data:  data[off+8 : off+size],
		})
		off += size
	}
	return entries, nil
}
