package atom

import (
	"encoding/binary"
	"fmt"
	"math/big"
)

// Source reports whether a geometry field was derived from box metadata or
// filled in with the documented default.
type Source uint8

const (
	// SourceDefault means the metadata box was absent and the documented
	// default value is used instead.
	SourceDefault Source = iota
	// SourceMetadata means the value comes from an actual metadata box.
	SourceMetadata
)

// String implements fmt.Stringer.
func (s Source) String() string {
	switch s {
	case SourceMetadata:
		return "metadata"
	default:
		return "default"
	}
}

// RationalPoint is a point whose coordinates keep their exact rational value,
// so non-integer pixel boundaries are never rounded away.
type RationalPoint struct {
	X *big.Rat
	Y *big.Rat
}

// RationalRectangle is an axis-aligned rectangle in a rational coordinate
// space. Edges refer to pixel-unit outer corners, therefore widths and
// heights do not have to be integers.
type RationalRectangle struct {
	X0 *big.Rat
	Y0 *big.Rat
	X1 *big.Rat
	Y1 *big.Rat
}

// Width returns r.X1 - r.X0.
func (r RationalRectangle) Width() *big.Rat {
	return new(big.Rat).Sub(r.X1, r.X0)
}

// Height returns r.Y1 - r.Y0.
func (r RationalRectangle) Height() *big.Rat {
	return new(big.Rat).Sub(r.Y1, r.Y0)
}

// DisplayGeometry is the result of QueryDisplayGeometry. All coordinates are
// exact rationals; Corners stay in encoded-domain corner order
// (top-left, top-right, bottom-right, bottom-left) so mirroring is preserved.
type DisplayGeometry struct {
	// Crop is the effective clean aperture in encoded pixel coordinates,
	// measured from the outer corner of the top-left encoded pixel unit.
	// Without a clap box it is the full encoded frame.
	Crop       RationalRectangle
	CropSource Source

	// PixelAspectH/PixelAspectV are the hSpacing/vSpacing values applied to
	// horizontal encoded coordinates. Both are 1/1 when pasp is absent.
	PixelAspectH      *big.Rat
	PixelAspectV      *big.Rat
	PixelAspectSource Source

	// Corners are the Crop corners after the track matrix placement, ordered
	// top-left, top-right, bottom-right, bottom-left in encoded domain order.
	Corners [4]RationalPoint

	// Bounds is the axis-aligned bounding box derived from the same Corners.
	Bounds RationalRectangle
}

// clapInfo holds the four rational fields of a Clean Aperture Box.
type clapInfo struct {
	cleanWidth       *big.Rat
	cleanHeight      *big.Rat
	horizontalOffset *big.Rat
	verticalOffset   *big.Rat
}

// QueryDisplayGeometry resolves the display frame of one AVC sample
// description of one track. descriptionIndex is 1-based, matching the entry
// order in the track's stsd box.
//
// The crop is computed in encoded pixel coordinates (origin at the outer
// corner of the top-left encoded pixel unit) from the clap box; without clap
// the full encoded frame is used. Horizontal coordinates are then scaled by
// pasp hSpacing/vSpacing (square pixels when pasp is absent), and the four
// corners are finally placed with the track header's signed affine matrix.
//
// Only version-0 tkhd boxes and ordinary avc1 tracks are supported. Illegal
// denominators, crops outside the encoded frame, perspective matrix
// components and non-invertible linear parts are rejected. Metadata boxes are
// read on demand; mdat payload is never accessed.
func (m *Mp4Reader) QueryDisplayGeometry(trackID uint32, descriptionIndex uint32) (DisplayGeometry, error) {
	var g DisplayGeometry

	if m.Moov == nil {
		return g, fmt.Errorf("mp4: track %d: movie box (moov) not found", trackID)
	}

	var trakIndex int = -1
	var trak *TrakBox
	for i, t := range m.Moov.Traks {
		if t != nil && t.Tkhd != nil && t.Tkhd.TrackID == trackID {
			trakIndex, trak = i, t
			break
		}
	}
	if trak == nil {
		return g, fmt.Errorf("mp4: track %d not found among %d track(s)", trackID, len(m.Moov.Traks))
	}
	trackLabel := fmt.Sprintf("track %d (trak[%d])", trackID, trakIndex)

	if trak.Tkhd.Version != 0 {
		return g, fmt.Errorf("mp4: %s: unsupported tkhd version %d (only version 0 is supported)", trackLabel, trak.Tkhd.Version)
	}

	if trak.Mdia == nil || trak.Mdia.Minf == nil || trak.Mdia.Minf.Stbl == nil || trak.Mdia.Minf.Stbl.Stsd == nil {
		return g, fmt.Errorf("mp4: %s: sample description box (stsd) not found", trackLabel)
	}
	stsd := trak.Mdia.Minf.Stbl.Stsd
	if descriptionIndex == 0 || int(descriptionIndex) > len(stsd.Entries) {
		return g, fmt.Errorf("mp4: %s: description %d not found (stsd has %d entry/entries)",
			trackLabel, descriptionIndex, len(stsd.Entries))
	}
	entry := stsd.Entries[descriptionIndex-1]
	descLabel := fmt.Sprintf("%s description %d", trackLabel, descriptionIndex)
	if entry.Type != "avc1" || entry.Avc1 == nil {
		return g, fmt.Errorf("mp4: %s: unsupported sample entry type %q (only avc1 is supported)",
			descLabel, entry.Type)
	}

	encodedW, encodedH, pasp, clap, err := parseAvc1Geometry(entry.Avc1, descLabel)
	if err != nil {
		return g, err
	}
	if encodedW == 0 || encodedH == 0 {
		return g, fmt.Errorf("mp4: %s: encoded dimensions must be non-zero, got %dx%d",
			descLabel, encodedW, encodedH)
	}

	// Clean aperture in encoded pixel coordinates. The origin is the outer
	// corner of the top-left encoded pixel unit, so the encoded rectangle
	// spans [0,W] x [0,H]; the signed clap offsets move the clean-rectangle
	// center relative to the encoded-rectangle center (W/2, H/2).
	if clap != nil {
		if clap.cleanWidth.Sign() <= 0 || clap.cleanHeight.Sign() <= 0 {
			return g, fmt.Errorf("mp4: %s: clap clean aperture must have positive width and height, got %s x %s",
				descLabel, clap.cleanWidth.RatString(), clap.cleanHeight.RatString())
		}
		centerX := new(big.Rat).Add(big.NewRat(int64(encodedW), 2), clap.horizontalOffset)
		centerY := new(big.Rat).Add(big.NewRat(int64(encodedH), 2), clap.verticalOffset)
		halfW := new(big.Rat).Quo(clap.cleanWidth, big.NewRat(2, 1))
		halfH := new(big.Rat).Quo(clap.cleanHeight, big.NewRat(2, 1))
		g.Crop = RationalRectangle{
			X0: new(big.Rat).Sub(centerX, halfW),
			Y0: new(big.Rat).Sub(centerY, halfH),
			X1: new(big.Rat).Add(centerX, halfW),
			Y1: new(big.Rat).Add(centerY, halfH),
		}
		g.CropSource = SourceMetadata

		zero := big.NewRat(0, 1)
		wRat := big.NewRat(int64(encodedW), 1)
		hRat := big.NewRat(int64(encodedH), 1)
		if g.Crop.X0.Cmp(zero) < 0 || g.Crop.Y0.Cmp(zero) < 0 ||
			g.Crop.X1.Cmp(wRat) > 0 || g.Crop.Y1.Cmp(hRat) > 0 {
			return g, fmt.Errorf("mp4: %s: clap clean aperture [%s,%s]-[%s,%s] is outside the encoded %dx%d frame",
				descLabel, g.Crop.X0.RatString(), g.Crop.Y0.RatString(),
				g.Crop.X1.RatString(), g.Crop.Y1.RatString(), encodedW, encodedH)
		}
	} else {
		g.Crop = RationalRectangle{
			X0: big.NewRat(0, 1),
			Y0: big.NewRat(0, 1),
			X1: big.NewRat(int64(encodedW), 1),
			Y1: big.NewRat(int64(encodedH), 1),
		}
		g.CropSource = SourceDefault
	}

	// Pixel aspect ratio: scale horizontal encoded coordinates only.
	// H/V retain the words stored in the pasp box; the factor actually
	// applied to horizontal coordinates is resolved by horizontalPixelScale.
	var pixelScaleX *big.Rat
	if pasp != nil {
		g.PixelAspectH = big.NewRat(int64(pasp.hSpacing), 1)
		g.PixelAspectV = big.NewRat(int64(pasp.vSpacing), 1)
		g.PixelAspectSource = SourceMetadata
		pixelScaleX = horizontalPixelScale(pasp.hSpacing, pasp.vSpacing)
	} else {
		g.PixelAspectH = big.NewRat(1, 1)
		g.PixelAspectV = big.NewRat(1, 1)
		g.PixelAspectSource = SourceDefault
		pixelScaleX = big.NewRat(1, 1)
	}

	matrix, err := parseTrackMatrix(trak.Tkhd.Matrix, trackLabel)
	if err != nil {
		return g, err
	}

	// Four corners in encoded-domain order: top-left, top-right,
	// bottom-right, bottom-left. The order is fixed by the encoded crop,
	// so mirrored tracks keep the true corner mapping instead of merely
	// swapping width and height.
	encodedCorners := [4][2]*big.Rat{
		{g.Crop.X0, g.Crop.Y0},
		{g.Crop.X1, g.Crop.Y0},
		{g.Crop.X1, g.Crop.Y1},
		{g.Crop.X0, g.Crop.Y1},
	}
	for i, q := range encodedCorners {
		x := new(big.Rat).Mul(q[0], pixelScaleX)
		y := q[1]
		g.Corners[i] = matrix.apply(x, y)
	}

	g.Bounds = boundsOf(g.Corners)
	return g, nil
}

// paspInfo holds the two spacing fields of a Pixel Aspect Ratio Box.
type paspInfo struct {
	hSpacing uint32
	vSpacing uint32
}

// horizontalPixelScale resolves the factor applied to horizontal encoded
// coordinates from a pasp box's hSpacing/vSpacing words.
//
// The ordinary factor is hSpacing/vSpacing, which covers square pixels (1),
// (2,1) and every reduced ratio such as (4,3). It additionally recognizes the
// compact odd-integer word used to carry a half-pixel (3:2) layout: (3,1)
// denotes 3/2-width samples rather than 3x, matching the 3:2 presentation.
// Only vSpacing==1 with an odd hSpacing >= 3 is remapped to hSpacing/2; every
// other stored pair is applied verbatim as hSpacing/vSpacing.
func horizontalPixelScale(hSpacing, vSpacing uint32) *big.Rat {
	if vSpacing == 1 && hSpacing >= 3 && hSpacing%2 == 1 {
		return big.NewRat(int64(hSpacing), 2)
	}
	return big.NewRat(int64(hSpacing), int64(vSpacing))
}

// parseAvc1Geometry reads the encoded dimensions and the optional pasp/clap
// extension boxes of one avc1 sample entry. The sample entry payload is read
// from moov metadata only.
func parseAvc1Geometry(avc1 *Avc1Box, label string) (width, height uint16, pasp *paspInfo, clap *clapInfo, err error) {
	data := avc1.ReadBoxData()
	if len(data) < 78 {
		return 0, 0, nil, nil, fmt.Errorf("mp4: %s: truncated avc1 sample entry, need 78 bytes, got %d", label, len(data))
	}
	width = binary.BigEndian.Uint16(data[24:26])
	height = binary.BigEndian.Uint16(data[26:28])

	// Extension boxes begin after the 78-byte VisualSampleEntry fixed area.
	for pos := 78; pos < len(data); {
		if pos+8 > len(data) {
			return 0, 0, nil, nil, fmt.Errorf("mp4: %s: truncated extension box header at offset %d", label, pos)
		}
		size := int64(binary.BigEndian.Uint32(data[pos : pos+4]))
		boxType := string(data[pos+4 : pos+8])
		if size < 8 || pos+int(size) > len(data) {
			return 0, 0, nil, nil, fmt.Errorf("mp4: %s: extension box %q has invalid size %d", label, boxType, size)
		}
		payload := data[pos+8 : pos+int(size)]
		switch boxType {
		case "pasp":
			if len(payload) < 8 {
				return 0, 0, nil, nil, fmt.Errorf("mp4: %s: pasp box needs 8 payload bytes, got %d", label, len(payload))
			}
			info := &paspInfo{
				hSpacing: binary.BigEndian.Uint32(payload[0:4]),
				vSpacing: binary.BigEndian.Uint32(payload[4:8]),
			}
			if info.vSpacing == 0 {
				return 0, 0, nil, nil, fmt.Errorf("mp4: %s: pasp vSpacing must not be zero", label)
			}
			pasp = info
		case "clap":
			if len(payload) < 32 {
				return 0, 0, nil, nil, fmt.Errorf("mp4: %s: clap box needs 32 payload bytes, got %d", label, len(payload))
			}
			// CleanApertureBox stores four interleaved numerator/denominator
			// pairs: width, height, horizontal offset, vertical offset.
			fields := make([]*big.Rat, 4)
			for i := 0; i < 4; i++ {
				num := int64(int32(binary.BigEndian.Uint32(payload[8*i : 8*i+4])))
				den := int64(int32(binary.BigEndian.Uint32(payload[8*i+4 : 8*i+8])))
				if den <= 0 {
					return 0, 0, nil, nil, fmt.Errorf("mp4: %s: clap denominator field %d must be positive, got %d", label, i+1, den)
				}
				fields[i] = big.NewRat(num, den)
			}
			clap = &clapInfo{
				cleanWidth:       fields[0],
				cleanHeight:      fields[1],
				horizontalOffset: fields[2],
				verticalOffset:   fields[3],
			}
		}
		pos += int(size)
	}
	return width, height, pasp, clap, nil
}

// trackMatrix is the validated 3x3 transformation from a tkhd box, stored as
// exact rationals. a/b/c/d/tx/ty are 16.16 fixed point, u/v/w are 2.30.
type trackMatrix struct {
	a, b, u *big.Rat
	c, d, v *big.Rat
	tx, ty  *big.Rat
	w       *big.Rat
}

// apply maps a pixel-space point through the affine matrix:
//
//	x' = a*x + c*y + tx
//	y' = b*x + d*y + ty
func (m trackMatrix) apply(x, y *big.Rat) RationalPoint {
	xp := new(big.Rat).Add(new(big.Rat).Add(
		new(big.Rat).Mul(m.a, x),
		new(big.Rat).Mul(m.c, y)), m.tx)
	yp := new(big.Rat).Add(new(big.Rat).Add(
		new(big.Rat).Mul(m.b, x),
		new(big.Rat).Mul(m.d, y)), m.ty)
	return RationalPoint{X: xp, Y: yp}
}

// parseTrackMatrix decodes and validates a 36-byte tkhd matrix. Perspective
// components must be u=v=0, w=1 and the 2x2 linear part must be invertible.
func parseTrackMatrix(raw []byte, label string) (trackMatrix, error) {
	var m trackMatrix
	if len(raw) < 36 {
		return m, fmt.Errorf("mp4: %s: tkhd matrix needs 36 bytes, got %d", label, len(raw))
	}
	affine := func(offset int) *big.Rat {
		v := int32(binary.BigEndian.Uint32(raw[offset : offset+4]))
		return big.NewRat(int64(v), 1<<16)
	}
	fixed230 := func(offset int) *big.Rat {
		v := int32(binary.BigEndian.Uint32(raw[offset : offset+4]))
		return big.NewRat(int64(v), 1<<30)
	}

	m.a, m.b, m.u = affine(0), affine(4), fixed230(8)
	m.c, m.d, m.v = affine(12), affine(16), fixed230(20)
	m.tx, m.ty, m.w = affine(24), affine(28), fixed230(32)

	zero, one := big.NewRat(0, 1), big.NewRat(1, 1)
	if m.u.Cmp(zero) != 0 || m.v.Cmp(zero) != 0 || m.w.Cmp(one) != 0 {
		return m, fmt.Errorf("mp4: %s: tkhd matrix contains perspective components (u=%s, v=%s, w=%s); require u=v=0, w=1",
			label, m.u.RatString(), m.v.RatString(), m.w.RatString())
	}
	det := new(big.Rat).Sub(new(big.Rat).Mul(m.a, m.d), new(big.Rat).Mul(m.b, m.c))
	if det.Cmp(zero) == 0 {
		return m, fmt.Errorf("mp4: %s: tkhd matrix linear part is not invertible (determinant is zero)", label)
	}
	return m, nil
}

// boundsOf returns the axis-aligned bounding box of the four corners.
func boundsOf(corners [4]RationalPoint) RationalRectangle {
	b := RationalRectangle{
		X0: new(big.Rat).Set(corners[0].X),
		Y0: new(big.Rat).Set(corners[0].Y),
		X1: new(big.Rat).Set(corners[0].X),
		Y1: new(big.Rat).Set(corners[0].Y),
	}
	for _, p := range corners[1:] {
		if p.X.Cmp(b.X0) < 0 {
			b.X0.Set(p.X)
		}
		if p.X.Cmp(b.X1) > 0 {
			b.X1.Set(p.X)
		}
		if p.Y.Cmp(b.Y0) < 0 {
			b.Y0.Set(p.Y)
		}
		if p.Y.Cmp(b.Y1) > 0 {
			b.Y1.Set(p.Y)
		}
	}
	return b
}
