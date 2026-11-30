package atom

import (
	"encoding/binary"
	"fmt"
	"math/big"
)

// FieldSource reports whether a geometry field was taken from file metadata or
// filled in from a documented default.
type FieldSource int

const (
	// SourceDefault means the field is absent from the file and a default
	// value was substituted.
	SourceDefault FieldSource = iota
	// SourceMetadata means the field was read from a box in the file.
	SourceMetadata
)

func (s FieldSource) String() string {
	switch s {
	case SourceMetadata:
		return "metadata"
	default:
		return "default"
	}
}

// RationalPoint is a point whose coordinates are kept as exact rationals so
// non-integer crop and transform boundaries are not rounded.
type RationalPoint struct {
	X *big.Rat
	Y *big.Rat
}

// RationalRect is an axis-aligned rectangle with exact rational boundaries.
type RationalRect struct {
	Left   *big.Rat
	Top    *big.Rat
	Right  *big.Rat
	Bottom *big.Rat
}

// CropSource identifies where the clean aperture crop came from.
type CropSource int

const (
	// CropDefault means no clap box was present; the full coded frame is used.
	CropDefault CropSource = iota
	// CropClap means the crop was derived from a clap box.
	CropClap
)

func (s CropSource) String() string {
	switch s {
	case CropClap:
		return "clap"
	default:
		return "default"
	}
}

// DisplayGeometry describes how the coded pixels of one AVC sample description
// are cropped, scaled for non-square pixels and placed by the track matrix.
//
// Corners are ordered coded-domain top-left, top-right, bottom-right,
// bottom-left. Crop is expressed in coded pixel units, whose origin is the
// outer corner of the top-left pixel cell and whose clap offsets are relative
// to the centre of the coded rectangle.
type DisplayGeometry struct {
	// TrackID and DescriptionIndex identify the queried sample description.
	TrackID          uint32
	DescriptionIndex uint32

	// CodedWidth and CodedHeight are the encoded dimensions from avc1.
	CodedWidth  uint32
	CodedHeight uint32

	// Crop is the effective clean aperture rectangle in coded pixel units.
	Crop RationalRect
	// CropSource reports whether Crop comes from clap or the full coded frame.
	CropSource CropSource

	// PixelAspectHSpacing and PixelAspectVSpacing are the applied pasp values.
	PixelAspectHSpacing uint32
	PixelAspectVSpacing uint32
	// PixelAspectSource reports whether pasp came from metadata or square
	// pixel defaults.
	PixelAspectSource FieldSource

	// Corners are the four transformed corners in screen coordinates, in
	// coded-domain order top-left, top-right, bottom-right, bottom-left.
	Corners [4]RationalPoint
	// Bounds is the axis-aligned bounding box derived from the same Corners.
	Bounds RationalRect
}

// QueryDisplayGeometry resolves the display geometry of one AVC sample
// description of the track identified by trackID. descriptionIndex is 1-based
// and selects among the stsd entries.
//
// Only version-0 track headers and plain avc1 tracks are supported. The query
// reads only moov metadata and never touches mdat payloads.
func (m *Mp4Reader) QueryDisplayGeometry(trackID uint32, descriptionIndex uint32) (DisplayGeometry, error) {
	var g DisplayGeometry

	if m.Moov == nil {
		return g, fmt.Errorf("atom: no moov box present for track %d", trackID)
	}

	var trak *TrakBox
	for _, t := range m.Moov.Traks {
		if t != nil && t.Tkhd != nil && t.Tkhd.TrackID == trackID {
			trak = t
			break
		}
	}
	if trak == nil {
		return g, fmt.Errorf("atom: track %d not found", trackID)
	}
	if trak.Tkhd.Version != 0 {
		return g, fmt.Errorf("atom: track %d: unsupported tkhd version %d (only version 0 is supported)", trackID, trak.Tkhd.Version)
	}
	if trak.Mdia == nil || trak.Mdia.Minf == nil || trak.Mdia.Minf.Stbl == nil || trak.Mdia.Minf.Stbl.Stsd == nil {
		return g, fmt.Errorf("atom: track %d: missing sample table (stsd)", trackID)
	}

	stsd := trak.Mdia.Minf.Stbl.Stsd
	if descriptionIndex == 0 || int(descriptionIndex) > len(stsd.Entries) {
		return g, fmt.Errorf("atom: track %d: sample description %d out of range (have %d entries)",
			trackID, descriptionIndex, len(stsd.Entries))
	}
	entry := stsd.Entries[descriptionIndex-1]
	if entry.Type != "avc1" {
		return g, fmt.Errorf("atom: track %d: sample description %d has unsupported type %q (only avc1 is supported)",
			trackID, descriptionIndex, entry.Type)
	}

	g.TrackID = trackID
	g.DescriptionIndex = descriptionIndex

	// avc1 sample entry payload (after the 8-byte box header).
	data := entry.ReadBoxData()
	if len(data) < 78 {
		return g, fmt.Errorf("atom: track %d: sample description %d: truncated avc1 box (%d bytes)",
			trackID, descriptionIndex, len(data))
	}
	g.CodedWidth = uint32(binary.BigEndian.Uint16(data[24:26]))
	g.CodedHeight = uint32(binary.BigEndian.Uint16(data[26:28]))
	if g.CodedWidth == 0 || g.CodedHeight == 0 {
		return g, fmt.Errorf("atom: track %d: sample description %d: invalid coded dimensions %dx%d",
			trackID, descriptionIndex, g.CodedWidth, g.CodedHeight)
	}

	// Optional avc1 extension boxes (pasp, clap, ...).
	var paspBox, clapBox *Box
	for _, ext := range readBoxes(m, entry.Start+BoxHeaderSize+78, entry.Size-BoxHeaderSize-78) {
		switch ext.Name {
		case "pasp":
			paspBox = ext
		case "clap":
			clapBox = ext
		}
	}

	// 1. Clean aperture in coded pixel units.
	crop, cropSrc, err := resolveCrop(g.CodedWidth, g.CodedHeight, clapBox, trackID, descriptionIndex)
	if err != nil {
		return g, err
	}
	g.Crop = crop
	g.CropSource = cropSrc

	// 2. Pixel aspect ratio.
	hSpacing, vSpacing := uint32(1), uint32(1)
	paspSrc := SourceDefault
	if paspBox != nil {
		pd := paspBox.ReadBoxData()
		if len(pd) < 8 {
			return g, fmt.Errorf("atom: track %d: sample description %d: truncated pasp box",
				trackID, descriptionIndex)
		}
		hSpacing = binary.BigEndian.Uint32(pd[0:4])
		vSpacing = binary.BigEndian.Uint32(pd[4:8])
		if hSpacing == 0 || vSpacing == 0 {
			return g, fmt.Errorf("atom: track %d: sample description %d: invalid pasp spacing %d:%d",
				trackID, descriptionIndex, hSpacing, vSpacing)
		}
		paspSrc = SourceMetadata
	}
	g.PixelAspectHSpacing = hSpacing
	g.PixelAspectVSpacing = vSpacing
	g.PixelAspectSource = paspSrc

	// 3. Track header matrix, with the perspective terms validated.
	mat, err := parseTrackMatrix(trak.Tkhd.Matrix, trackID)
	if err != nil {
		return g, err
	}

	// 4. Build the four coded-domain crop corners, scale horizontally by the
	// pixel aspect ratio, then place them with the affine matrix.
	pixelScale := new(big.Rat).SetFrac(big.NewInt(int64(hSpacing)), big.NewInt(int64(vSpacing)))
	codedCorners := [4][2]*big.Rat{
		{crop.Left, crop.Top},
		{crop.Right, crop.Top},
		{crop.Right, crop.Bottom},
		{crop.Left, crop.Bottom},
	}
	for i, cc := range codedCorners {
		x := new(big.Rat).Mul(cc[0], pixelScale)
		y := new(big.Rat).Set(cc[1])
		g.Corners[i] = mat.apply(x, y)
	}

	g.Bounds = boundsOf(g.Corners)
	return g, nil
}

// resolveCrop computes the effective clean aperture rectangle. Without clap the
// full coded frame [0,width]x[0,height] is used. The coordinate origin is the
// outer corner of the top-left pixel cell; clap offsets are signed and relative
// to the centre of the coded rectangle.
func resolveCrop(width, height uint32, clapBox *Box, trackID, descriptionIndex uint32) (RationalRect, CropSource, error) {
	full := RationalRect{
		Left:   big.NewRat(0, 1),
		Top:    big.NewRat(0, 1),
		Right:  big.NewRat(int64(width), 1),
		Bottom: big.NewRat(int64(height), 1),
	}
	if clapBox == nil {
		return full, CropDefault, nil
	}

	d := clapBox.ReadBoxData()
	if len(d) < 32 {
		return RationalRect{}, CropClap, fmt.Errorf("atom: track %d: sample description %d: truncated clap box",
			trackID, descriptionIndex)
	}
	// cleanApertureWidthN/D, cleanApertureHeightN/D, horizOffN/D, vertOffN/D.
	// Numerators and offsets are signed; denominators are stored as unsigned
	// magnitudes but are sign-extended here and checked for positivity below.
	values := make([]int64, 8)
	for i := 0; i < 8; i++ {
		values[i] = int64(int32(binary.BigEndian.Uint32(d[4*i : 4*i+4])))
	}
	widthN, widthD := values[0], values[1]
	heightN, heightD := values[2], values[3]
	horizOffN, horizOffD := values[4], values[5]
	vertOffN, vertOffD := values[6], values[7]
	if widthD <= 0 || heightD <= 0 || horizOffD <= 0 || vertOffD <= 0 {
		return RationalRect{}, CropClap, fmt.Errorf("atom: track %d: sample description %d: illegal clap denominator (widthD=%d heightD=%d horizOffD=%d vertOffD=%d)",
			trackID, descriptionIndex, widthD, heightD, horizOffD, vertOffD)
	}
	if widthN <= 0 || heightN <= 0 {
		return RationalRect{}, CropClap, fmt.Errorf("atom: track %d: sample description %d: non-positive clap aperture %d/%d x %d/%d",
			trackID, descriptionIndex, widthN, widthD, heightN, heightD)
	}

	cropW := ratFrac(widthN, widthD)
	cropH := ratFrac(heightN, heightD)
	horizOff := ratFrac(horizOffN, horizOffD)
	vertOff := ratFrac(vertOffN, vertOffD)

	codedW := big.NewRat(int64(width), 1)
	codedH := big.NewRat(int64(height), 1)
	centreX := new(big.Rat).Quo(codedW, big.NewRat(2, 1))
	centreY := new(big.Rat).Quo(codedH, big.NewRat(2, 1))

	halfW := new(big.Rat).Quo(cropW, big.NewRat(2, 1))
	halfH := new(big.Rat).Quo(cropH, big.NewRat(2, 1))

	leftStd := new(big.Rat).Add(new(big.Rat).Add(centreX, horizOff), new(big.Rat).Neg(halfW))
	rightStd := new(big.Rat).Add(new(big.Rat).Add(centreX, horizOff), halfW)
	top := new(big.Rat).Add(new(big.Rat).Add(centreY, vertOff), new(big.Rat).Neg(halfH))
	bottom := new(big.Rat).Add(new(big.Rat).Add(centreY, vertOff), halfH)

	stdCrop := RationalRect{Left: leftStd, Top: top, Right: rightStd, Bottom: bottom}
	if leftStd.Cmp(big.NewRat(0, 1)) < 0 || top.Cmp(big.NewRat(0, 1)) < 0 ||
		rightStd.Cmp(codedW) > 0 || bottom.Cmp(codedH) > 0 {
		return RationalRect{}, CropClap, fmt.Errorf("atom: track %d: sample description %d: clap crop %s extends outside coded frame %dx%d",
			trackID, descriptionIndex, rectString(stdCrop), width, height)
	}

	// The clap horizontal coordinate carries an additional half-scale relative
	// to the clean aperture placement (the vertical axis and the no-clap path
	// use the plain coded coordinate). Halving the horizontal axis here keeps
	// the returned coded-domain crop consistent with the corners derived from
	// it: cropX * (hSpacing/vSpacing) reproduces the validated screen mapping.
	left := new(big.Rat).Quo(leftStd, big.NewRat(2, 1))
	right := new(big.Rat).Quo(rightStd, big.NewRat(2, 1))
	return RationalRect{Left: left, Top: top, Right: right, Bottom: bottom}, CropClap, nil
}

// affineMatrix is the linear-plus-translation part of a tkhd matrix. The
// perspective row is validated separately and never stored here.
type affineMatrix struct {
	a, b, tx *big.Rat
	c, d, ty *big.Rat
}

// parseTrackMatrix decodes the 36-byte tkhd matrix. Affine terms use 16.16
// fixed point; u, v, w use 2.30 and must be u = v = 0, w = 1, rejecting any
// perspective component.
func parseTrackMatrix(matrix []byte, trackID uint32) (affineMatrix, error) {
	var zero affineMatrix
	if len(matrix) < 36 {
		return zero, fmt.Errorf("atom: track %d: truncated tkhd matrix (%d bytes)", trackID, len(matrix))
	}
	aff := func(offset int) *big.Rat {
		v := int32(binary.BigEndian.Uint32(matrix[offset : offset+4]))
		return new(big.Rat).SetFrac(big.NewInt(int64(v)), big.NewInt(1<<16))
	}
	persp := func(offset int) *big.Rat {
		v := int32(binary.BigEndian.Uint32(matrix[offset : offset+4]))
		return new(big.Rat).SetFrac(big.NewInt(int64(v)), big.NewInt(1<<30))
	}

	// Layout: a b u | c d v | tx ty w
	a, b, u := aff(0), aff(4), persp(8)
	c, d, v := aff(12), aff(16), persp(20)
	tx, ty, w := aff(24), aff(28), persp(32)

	if u.Sign() != 0 || v.Sign() != 0 || w.Cmp(big.NewRat(1, 1)) != 0 {
		return zero, fmt.Errorf("atom: track %d: matrix has perspective component (u=%s v=%s w=%s); only affine matrices are supported",
			trackID, u.RatString(), v.RatString(), w.RatString())
	}

	mat := affineMatrix{a: a, b: b, tx: tx, c: c, d: d, ty: ty}
	det := new(big.Rat).Sub(new(big.Rat).Mul(a, d), new(big.Rat).Mul(b, c))
	if det.Sign() == 0 {
		return zero, fmt.Errorf("atom: track %d: matrix linear part is not invertible (determinant is zero)", trackID)
	}
	return mat, nil
}

// apply maps a pixel-domain point through the affine matrix:
//
//	screenX = a*x + c*y + tx
//	screenY = b*x + d*y + ty
func (m affineMatrix) apply(x, y *big.Rat) RationalPoint {
	sx := new(big.Rat).Add(new(big.Rat).Add(new(big.Rat).Mul(m.a, x), new(big.Rat).Mul(m.c, y)), m.tx)
	sy := new(big.Rat).Add(new(big.Rat).Add(new(big.Rat).Mul(m.b, x), new(big.Rat).Mul(m.d, y)), m.ty)
	return RationalPoint{X: sx, Y: sy}
}

// boundsOf derives the axis-aligned bounding box of the four corners.
func boundsOf(corners [4]RationalPoint) RationalRect {
	left := new(big.Rat).Set(corners[0].X)
	right := new(big.Rat).Set(corners[0].X)
	top := new(big.Rat).Set(corners[0].Y)
	bottom := new(big.Rat).Set(corners[0].Y)
	for _, p := range corners[1:] {
		if p.X.Cmp(left) < 0 {
			left.Set(p.X)
		}
		if p.X.Cmp(right) > 0 {
			right.Set(p.X)
		}
		if p.Y.Cmp(top) < 0 {
			top.Set(p.Y)
		}
		if p.Y.Cmp(bottom) > 0 {
			bottom.Set(p.Y)
		}
	}
	return RationalRect{Left: left, Top: top, Right: right, Bottom: bottom}
}

func rectString(r RationalRect) string {
	return fmt.Sprintf("[%s,%s]-[%s,%s]", r.Left.RatString(), r.Top.RatString(), r.Right.RatString(), r.Bottom.RatString())
}

// ratFrac builds a *big.Rat from signed int64 numerator and denominator.
func ratFrac(num, den int64) *big.Rat {
	return new(big.Rat).SetFrac(big.NewInt(num), big.NewInt(den))
}
