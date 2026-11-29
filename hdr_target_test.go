package fauxgl

import (
	"image"
	"image/color"
	"math"
	"testing"

	"github.com/fogleman/fauxgl/task_support/taskcheck"
)

// flatVertexColorShader is a custom shader without the optional HDR entry
// point; HDR mode must fall back to its Fragment result.
type flatVertexColorShader struct{}

func (s flatVertexColorShader) Vertex(v Vertex) Vertex {
	v.Output = Identity().MulPositionW(v.Position)
	return v
}

func (s flatVertexColorShader) Fragment(v Vertex) Color {
	return v.Color
}

// alwaysDiscardShader discards every fragment.
type alwaysDiscardShader struct{}

func (s alwaysDiscardShader) Vertex(v Vertex) Vertex {
	v.Output = Identity().MulPositionW(v.Position)
	return v
}

func (s alwaysDiscardShader) Fragment(v Vertex) Color {
	return Discard
}

func hdrSeedTriangle() *Triangle {
	return NewTriangleForPoints(Vector{-.8, -.7, 0}, Vector{.7, -.6, 0}, Vector{-.1, .8, 0})
}

func hdrFullScreenTriangle(z float64) *Triangle {
	return NewTriangleForPoints(Vector{-1, -1, z}, Vector{3, -1, z}, Vector{-1, 3, z})
}

func hdrColoredTriangle(z float64, c Color) *Triangle {
	v := func(x, y float64) Vertex {
		return Vertex{Position: Vector{x, y, z}, Color: c}
	}
	return NewTriangle(v(-1, -1), v(3, -1), v(-1, 3))
}

func closeEnough(a, b float64) bool {
	return math.Abs(a-b) < 1e-9
}

func colorClose(a, b Color) bool {
	return closeEnough(a.R, b.R) && closeEnough(a.G, b.G) &&
		closeEnough(a.B, b.B) && closeEnough(a.A, b.A)
}

func TestHDRCommit(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Phong shading keeps values above 1 in the HDR target while the
		// regular Fragment path and the byte buffer keep clamping.
		dc := NewContext(24, 20)
		dc.Cull = CullNone
		s := NewPhongShader(Identity(), Vector{0, 0, 1}, Vector{0, 0, 2})
		s.ObjectColor = Color{4, 2, .5, 1}
		s.AmbientColor = White
		s.DiffuseColor = Black
		s.SpecularPower = 0
		dc.Shader = s
		dc.EnableHDR()
		info := dc.DrawTriangle(hdrSeedTriangle())
		snap := dc.HDRSnapshot()
		p := snap[10*24+12]
		c.Check(info.UpdatedPixels > 0, "phong: no pixels updated")
		c.Check(colorClose(p, Color{4, 2, .5, 1}), "phong: HDR pixel = %+v", p)
		raw := s.Fragment(Vertex{Position: Vector{}, Normal: Vector{0, 0, 1}})
		c.Check(raw.R == 1 && raw.G == 1 && closeEnough(raw.B, .5),
			"phong: Fragment must still clamp, got %+v", raw)
		hdrRaw := s.FragmentHDR(Vertex{Position: Vector{}, Normal: Vector{0, 0, 1}})
		c.Check(colorClose(hdrRaw, Color{4, 2, .5, 1}),
			"phong: FragmentHDR = %+v", hdrRaw)
		bc := dc.ColorBuffer.NRGBAAt(12, 10)
		c.Check(bc == (color.NRGBA{}), "phong: byte buffer touched: %+v", bc)
		// re-enabling while enabled preserves contents
		dc.EnableHDR()
		c.Check(colorClose(dc.HDRSnapshot()[10*24+12], Color{4, 2, .5, 1}),
			"phong: repeated EnableHDR lost contents")

		// custom shader without FragmentHDR falls back to Fragment
		dc2 := NewContext(24, 20)
		dc2.Cull = CullNone
		dc2.Shader = NewSolidColorShader(Identity(), Color{2.5, 1.5, 0.25, 1})
		dc2.EnableHDR()
		dc2.DrawTriangle(hdrSeedTriangle())
		p = dc2.HDRSnapshot()[10*24+12]
		c.Check(colorClose(p, Color{2.5, 1.5, 0.25, 1}),
			"fallback: HDR pixel = %+v", p)

		// layered alpha blending follows Pout=Cs*As+Pd*(1-As)
		// (pixel (2,5) avoids the shared edge of the clipped full-screen
		// triangle, whose edge pixels are rasterized by both halves)
		at := 5*8 + 2
		dc3 := NewContext(8, 8)
		dc3.Cull = CullNone
		dc3.EnableHDR()
		dc3.ClearColorBufferWith(Color{0, 0, 1, 1})
		sh := NewSolidColorShader(Identity(), Color{1, 0, 0, 0.5})
		dc3.Shader = sh
		dc3.DrawTriangle(hdrFullScreenTriangle(0))
		p = dc3.HDRSnapshot()[at]
		c.Check(colorClose(p, Color{0.5, 0, 0.5, 1}), "blend: layer 1 = %+v", p)
		sh.Color = Color{0, 1, 0, 0.5}
		dc3.DrawTriangle(hdrFullScreenTriangle(0))
		p = dc3.HDRSnapshot()[at]
		c.Check(colorClose(p, Color{0.25, 0.5, 0.25, 1}), "blend: layer 2 = %+v", p)
		// without alpha blending the premultiplied source replaces the pixel
		dc3.AlphaBlend = false
		sh.Color = Color{1, 0, 0, 0.5}
		dc3.DrawTriangle(hdrFullScreenTriangle(0))
		p = dc3.HDRSnapshot()[at]
		c.Check(colorClose(p, Color{0.5, 0, 0, 0.5}), "replace: %+v", p)
		dc3.AlphaBlend = true

		// discarded fragments never commit
		dc4 := NewContext(8, 8)
		dc4.Cull = CullNone
		dc4.EnableHDR()
		dc4.Shader = alwaysDiscardShader{}
		info = dc4.DrawTriangle(hdrFullScreenTriangle(0))
		c.Check(info.UpdatedPixels == 0, "discard: updated %d pixels", info.UpdatedPixels)
		c.Check(colorClose(dc4.HDRSnapshot()[4*8+4], Transparent),
			"discard: target changed")

		// depth testing, depth bias and the read/write masks still apply
		dc5 := NewContext(8, 8)
		dc5.Cull = CullNone
		dc5.EnableHDR()
		sh5 := NewSolidColorShader(Identity(), Color{1, 0, 0, 1})
		dc5.Shader = sh5
		near := hdrFullScreenTriangle(0.2)
		far := hdrFullScreenTriangle(0.6)
		dc5.DrawTriangle(far)
		sh5.Color = Color{0, 1, 0, 1}
		dc5.DrawTriangle(near)
		sh5.Color = Color{0, 0, 1, 1}
		dc5.DrawTriangle(hdrFullScreenTriangle(0.8))
		p = dc5.HDRSnapshot()[4*8+4]
		c.Check(colorClose(p, Color{0, 1, 0, 1}), "depth: nearest lost: %+v", p)
		dc5.DepthBias = 0.01
		dc5.DrawTriangle(near)
		p = dc5.HDRSnapshot()[4*8+4]
		c.Check(colorClose(p, Color{0, 1, 0, 1}), "depth bias: %+v", p)
		dc5.DepthBias = 0
		dc5.WriteColor = false
		sh5.Color = Color{0, 0, 1, 1}
		dc5.DrawTriangle(hdrFullScreenTriangle(0.1))
		p = dc5.HDRSnapshot()[4*8+4]
		c.Check(colorClose(p, Color{0, 1, 0, 1}), "WriteColor=false: %+v", p)
		// depth is stored in screen space: NDC z=0.1 maps to (0.1+1)/2
		c.Check(closeEnough(dc5.DepthBuffer[4*8+4], 0.55),
			"WriteColor=false: depth not written: %v", dc5.DepthBuffer[4*8+4])
		dc5.WriteColor = true
		dc5.WriteDepth = false
		dc5.ClearDepthBuffer()
		sh5.Color = Color{1, 0, 0, 1}
		dc5.DrawTriangle(far)
		sh5.Color = Color{0, 1, 0, 1}
		dc5.DrawTriangle(near)
		p = dc5.HDRSnapshot()[4*8+4]
		c.Check(colorClose(p, Color{0, 1, 0, 1}), "WriteDepth=false: %+v", p)
		c.Check(dc5.DepthBuffer[4*8+4] == math.MaxFloat64,
			"WriteDepth=false: depth written")
		dc5.WriteDepth = true
		dc5.ReadDepth = false
		sh5.Color = Color{0, 0, 1, 1}
		dc5.DrawTriangle(hdrFullScreenTriangle(0.9))
		p = dc5.HDRSnapshot()[4*8+4]
		c.Check(colorClose(p, Color{0, 0, 1, 1}), "ReadDepth=false: %+v", p)
		dc5.ReadDepth = true

		// clearing depth while HDR is enabled leaves the HDR target alone
		before := dc5.HDRSnapshot()
		dc5.ClearDepthBuffer()
		after := dc5.HDRSnapshot()
		same := true
		for i := range before {
			if before[i] != after[i] {
				same = false
			}
		}
		c.Check(same, "ClearDepthBuffer modified the HDR target")

		// thick lines go through the HDR target too
		dc6 := NewContext(24, 20)
		dc6.Cull = CullNone
		dc6.LineWidth = 4
		dc6.Shader = NewSolidColorShader(Identity(), Color{3, 0, 0, 1})
		dc6.EnableHDR()
		info = dc6.DrawLine(NewLineForPoints(Vector{-0.5, 0, 0}, Vector{0.5, 0, 0}))
		p = dc6.HDRSnapshot()[10*24+12]
		c.Check(info.UpdatedPixels > 0 && colorClose(p, Color{3, 0, 0, 1}),
			"line: info=%+v pixel=%+v", info, p)

		// triangles crossing the view volume are clipped then committed
		dc7 := NewContext(24, 20)
		dc7.Cull = CullNone
		dc7.Shader = NewSolidColorShader(Identity(), Color{0, 2, 0, 1})
		dc7.EnableHDR()
		clipped := NewTriangleForPoints(
			Vector{-0.5, -0.5, 0}, Vector{0.5, -0.5, 0}, Vector{0, 1.5, -3})
		info = dc7.DrawTriangle(clipped)
		found := false
		for _, q := range dc7.HDRSnapshot() {
			if colorClose(q, Color{0, 2, 0, 1}) {
				found = true
			}
		}
		c.Check(info.UpdatedPixels > 0 && found,
			"clipped: info=%+v found=%v", info, found)

		// clear color initializes the target; disable+enable reinitializes
		dc8 := NewContext(8, 8)
		dc8.ClearColor = Color{0.1, 0.2, 0.3, 1}
		dc8.EnableHDR()
		c.Check(colorClose(dc8.HDRSnapshot()[0], Color{0.1, 0.2, 0.3, 1}),
			"init: %+v", dc8.HDRSnapshot()[0])
		dc8.Shader = NewSolidColorShader(Identity(), Color{1, 1, 1, 1})
		dc8.Cull = CullNone
		dc8.DrawTriangle(hdrFullScreenTriangle(0))
		dc8.DisableHDR()
		c.Check(dc8.HDRSnapshot() == nil, "disabled: snapshot not nil")
		dc8.EnableHDR()
		c.Check(colorClose(dc8.HDRSnapshot()[0], Color{0.1, 0.2, 0.3, 1}),
			"re-enable did not reinitialize: %+v", dc8.HDRSnapshot()[0])
		// premultiplied clear color with alpha < 1
		dc8.DisableHDR()
		dc8.ClearColor = Color{0.4, 0.2, 0.1, 0.5}
		dc8.EnableHDR()
		c.Check(colorClose(dc8.HDRSnapshot()[3], Color{0.2, 0.1, 0.05, 0.5}),
			"premultiplied init: %+v", dc8.HDRSnapshot()[3])

		// parallel batch drawing with distinct depths resolves to nearest
		dc9 := NewContext(16, 16)
		dc9.Cull = CullNone
		dc9.Shader = flatVertexColorShader{}
		dc9.EnableHDR()
		var tris []*Triangle
		for i := 0; i < 64; i++ {
			z := 0.9 - float64(i)*0.01
			v := 1 - float64(i)*0.01
			tris = append(tris, hdrColoredTriangle(z, Color{v, v, v, 1}))
		}
		info = dc9.DrawTriangles(tris)
		p = dc9.HDRSnapshot()[8*16+8]
		want := 1 - 63*0.01
		c.Check(info.UpdatedPixels > 0 && colorClose(p, Color{want, want, want, 1}),
			"parallel: info=%+v pixel=%+v want %v", info, p, want)
	})
}

func TestBloomPyramid(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// 3x5 -> 2x3 area-weighted downsample of a non-constant image
		sw, sh := 3, 5
		src := make([]Color, sw*sh)
		for y := 0; y < sh; y++ {
			for x := 0; x < sw; x++ {
				src[y*sw+x] = Color{
					float64(x + 1),
					float64(y + 1),
					float64((x+1)*(y+2)) * 0.1,
					1,
				}
			}
		}
		dst := hdrDownsample(src, sw, sh, 2, 3)
		// hand-derived overlap weights for 3->2 columns and 5->3 rows
		wx := [2][3]float64{{1, 0.5, 0}, {0, 0.5, 1}}
		wy := [3][5]float64{
			{1, 2.0 / 3, 0, 0, 0},
			{0, 1.0 / 3, 1, 1.0 / 3, 0},
			{0, 0, 0, 2.0 / 3, 1},
		}
		for dy := 0; dy < 3; dy++ {
			for dx := 0; dx < 2; dx++ {
				var want Color
				var wsum float64
				for sy := 0; sy < 5; sy++ {
					for sx := 0; sx < 3; sx++ {
						w := wx[dx][sx] * wy[dy][sy]
						wsum += w
						want = want.Add(src[sy*sw+sx].MulScalar(w))
					}
				}
				want = want.DivScalar(wsum)
				got := dst[dy*2+dx]
				c.Check(colorClose(got, want),
					"downsample 3x5 (%d,%d): got %+v want %+v", dx, dy, got, want)
			}
		}

		// repeated halving collapses 3x5 to the overall mean at 1x1
		l1 := hdrDownsample(src, 3, 5, 2, 3)
		l2 := hdrDownsample(l1, 2, 3, 1, 2)
		l3 := hdrDownsample(l2, 1, 2, 1, 1)
		var mean Color
		for _, p := range src {
			mean = mean.Add(p)
		}
		mean = mean.DivScalar(float64(len(src)))
		c.Check(colorClose(l3[0], mean), "1x1 level: got %+v want %+v", l3[0], mean)

		// bilinear upsample aligns texel centers and clamps edges
		s2 := []Color{
			{0, 10, 0, 0}, {1, 20, 0, 0},
			{2, 30, 0, 0}, {3, 40, 0, 0},
		}
		up := hdrUpsampleBilinear(s2, 2, 2, 4, 4)
		for y := 0; y < 4; y++ {
			// normalized texel-center coordinates, clamped to [0, 1]
			fy := Clamp((float64(y)+0.5)*2.0/4.0-0.5, 0, 1)
			for x := 0; x < 4; x++ {
				fx := Clamp((float64(x)+0.5)*2.0/4.0-0.5, 0, 1)
				r := (1-fy)*((1-fx)*s2[0].R+fx*s2[1].R) + fy*((1-fx)*s2[2].R+fx*s2[3].R)
				g := (1-fy)*((1-fx)*s2[0].G+fx*s2[1].G) + fy*((1-fx)*s2[2].G+fx*s2[3].G)
				got := up[y*4+x]
				c.Check(closeEnough(got.R, r) && closeEnough(got.G, g),
					"upsample (%d,%d): got %+v want (%v,%v)", x, y, got, r, g)
			}
		}
		c.Check(up[3].R == 1 && up[15].R == 3, "upsample: edges not clamped")

		// full highlight -> pyramid -> reconstruction pipeline on 3x5
		scene := make([]Color, 15)
		for y := 0; y < 5; y++ {
			for x := 0; x < 3; x++ {
				scene[y*3+x] = Color{
					0.2 * float64(x+y),
					0.1 * float64(2*x+y),
					0.05 * float64(x+2*y),
					1,
				}
			}
		}
		scene[2*3+1] = Color{4, 3, 2, 1} // one hot pixel
		threshold := 0.5
		// independent reference: highlight extraction
		d0 := make([]Color, 15)
		for i, p := range scene {
			l := 0.2126*p.R + 0.7152*p.G + 0.0722*p.B
			if l <= 0 {
				continue
			}
			f := math.Max(l-threshold, 0) / l
			d0[i] = Color{p.R * f, p.G * f, p.B * f, 0}
		}
		d1 := hdrDownsample(d0, 3, 5, 2, 3)
		d2 := hdrDownsample(d1, 2, 3, 1, 2)
		u2 := d2
		up1 := hdrUpsampleBilinear(u2, 1, 2, 2, 3)
		u1 := make([]Color, 6)
		for i := range u1 {
			u1[i] = d1[i].Add(up1[i]).MulScalar(0.5)
		}
		up0 := hdrUpsampleBilinear(u1, 2, 3, 3, 5)
		want := make([]Color, 15)
		for i := range want {
			want[i] = d0[i].Add(up0[i]).MulScalar(0.5)
		}
		got := hdrBloom(scene, 3, 5, threshold, 3)
		for i := range got {
			c.Check(colorClose(got[i], want[i]),
				"bloom pixel %d: got %+v want %+v", i, got[i], want[i])
		}
		// a black scene produces no bloom at any level count
		black := make([]Color, 15)
		got = hdrBloom(black, 3, 5, 0, 5)
		for i := range got {
			c.Check(got[i] == (Color{}), "black bloom pixel %d: %+v", i, got[i])
		}
		// levels are capped at 1x1
		capped := hdrBloom(scene, 3, 5, threshold, 4) // 3x5->2x3->1x2->1x1
		over := hdrBloom(scene, 3, 5, threshold, 100)
		for i := range capped {
			c.Check(colorClose(capped[i], over[i]),
				"level cap pixel %d: %+v vs %+v", i, capped[i], over[i])
		}
	})
}

func TestHDRResolve(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		valid := HDRSettings{
			Background:     Color{0.05, 0.1, 0.15, 1},
			Exposure:       1.3,
			BloomThreshold: 0.5,
			BloomStrength:  0.8,
			BloomLevels:    3,
		}

		// resolving requires an enabled HDR target
		dc := NewContext(8, 8)
		_, err := dc.ResolveHDR(valid)
		c.Check(err != nil, "resolve without HDR enabled must fail")

		dc.Cull = CullNone
		dc.EnableHDR()

		// invalid settings are rejected
		bad := valid
		bad.Background = Color{0, 0, 0, 0.5}
		_, err = dc.ResolveHDR(bad)
		c.Check(err != nil, "background alpha != 1 must fail")
		bad = valid
		bad.Background = Color{-1, 0, 0, 1}
		_, err = dc.ResolveHDR(bad)
		c.Check(err != nil, "negative background must fail")
		bad = valid
		bad.Exposure = 0
		_, err = dc.ResolveHDR(bad)
		c.Check(err != nil, "zero exposure must fail")
		bad = valid
		bad.Exposure = -2
		_, err = dc.ResolveHDR(bad)
		c.Check(err != nil, "negative exposure must fail")
		bad = valid
		bad.BloomThreshold = -0.1
		_, err = dc.ResolveHDR(bad)
		c.Check(err != nil, "negative threshold must fail")
		bad = valid
		bad.BloomStrength = math.NaN()
		_, err = dc.ResolveHDR(bad)
		c.Check(err != nil, "NaN strength must fail")
		bad = valid
		bad.BloomLevels = 0
		_, err = dc.ResolveHDR(bad)
		c.Check(err != nil, "zero levels must fail")

		// build a scene: dim translucent base plus a bright Phong highlight
		dc.ClearColor = Color{0.2, 0.1, 0.05, 0.5}
		dc.ClearColorBuffer()
		phong := NewPhongShader(Identity(), Vector{0, 0, 1}, Vector{0, 0, 2})
		phong.ObjectColor = Color{4, 2, .5, 1}
		phong.AmbientColor = White
		phong.DiffuseColor = Black
		phong.SpecularPower = 0
		dc.Shader = phong
		dc.DrawTriangle(NewTriangleForPoints(
			Vector{-1, 1, 0}, Vector{1, 1, 0}, Vector{-1, -1, 0}))

		// independent reference for the whole resolve pipeline
		resolveRef := func(s HDRSettings) *image.NRGBA {
			snap := dc.HDRSnapshot()
			cc := make([]Color, len(snap))
			for i, p := range snap {
				t := 1 - p.A
				cc[i] = Color{
					p.R + s.Background.R*t,
					p.G + s.Background.G*t,
					p.B + s.Background.B*t,
					1,
				}
			}
			u := hdrBloom(cc, 8, 8, s.BloomThreshold, s.BloomLevels)
			im := image.NewNRGBA(image.Rect(0, 0, 8, 8))
			for i, p := range cc {
				r := 1 - math.Exp(-s.Exposure*(p.R+s.BloomStrength*u[i].R))
				g := 1 - math.Exp(-s.Exposure*(p.G+s.BloomStrength*u[i].G))
				b := 1 - math.Exp(-s.Exposure*(p.B+s.BloomStrength*u[i].B))
				j := im.PixOffset(i%8, i/8)
				im.Pix[j+0] = uint8(math.Round(srgbEncode(r) * 255))
				im.Pix[j+1] = uint8(math.Round(srgbEncode(g) * 255))
				im.Pix[j+2] = uint8(math.Round(srgbEncode(b) * 255))
				im.Pix[j+3] = 255
			}
			return im
		}

		before := dc.HDRSnapshot()
		im1, err := dc.ResolveHDR(valid)
		c.Check(err == nil, "valid resolve failed: %v", err)
		ref1 := resolveRef(valid)
		c.Check(im1.Bounds() == image.Rect(0, 0, 8, 8), "bounds: %v", im1.Bounds())
		match := true
		for i := range im1.Pix {
			if im1.Pix[i] != ref1.Pix[i] {
				match = false
			}
		}
		c.Check(match, "resolve output differs from reference")
		allOpaque := true
		for i := 3; i < len(im1.Pix); i += 4 {
			if im1.Pix[i] != 255 {
				allOpaque = false
			}
		}
		c.Check(allOpaque, "resolve output alpha must be 255")
		// bright highlight survives tone mapping brighter than the dim base
		hot := im1.NRGBAAt(2, 2)
		dim := im1.NRGBAAt(6, 6)
		c.Check(hot.R > dim.R && hot.G > dim.G,
			"exposure order: hot=%+v dim=%+v", hot, dim)

		// the float target is not modified by resolving
		after := dc.HDRSnapshot()
		same := true
		for i := range before {
			if before[i] != after[i] {
				same = false
			}
		}
		c.Check(same, "resolve modified the HDR target")

		// snapshots are copies owned by the caller
		snap := dc.HDRSnapshot()
		snap[0] = Color{99, 99, 99, 99}
		c.Check(dc.HDRSnapshot()[0] == before[0], "snapshot aliases the target")

		// re-resolving with a different exposure does not accumulate bloom
		// and previously returned images are left alone
		im1copy := make([]byte, len(im1.Pix))
		copy(im1copy, im1.Pix)
		stronger := valid
		stronger.Exposure = 2.5
		im2, err := dc.ResolveHDR(stronger)
		c.Check(err == nil, "second resolve failed: %v", err)
		ref2 := resolveRef(stronger)
		match = true
		for i := range im2.Pix {
			if im2.Pix[i] != ref2.Pix[i] {
				match = false
			}
		}
		c.Check(match, "second resolve differs from reference")
		same = true
		for i := range im1.Pix {
			if im1.Pix[i] != im1copy[i] {
				same = false
			}
		}
		c.Check(same, "second resolve mutated the first image")
		im3, _ := dc.ResolveHDR(valid)
		same = true
		for i := range im3.Pix {
			if im3.Pix[i] != im1copy[i] {
				same = false
			}
		}
		c.Check(same, "repeated resolve with same settings differs")

		// threshold applies before exposure: a pixel just below the
		// threshold contributes no bloom even at high exposure
		dc2 := NewContext(4, 4)
		dc2.Cull = CullNone
		dc2.EnableHDR()
		dc2.Shader = NewSolidColorShader(Identity(), Color{0.4, 0.4, 0.4, 1})
		dc2.DrawTriangle(hdrFullScreenTriangle(0))
		s := HDRSettings{
			Background:     Black,
			Exposure:       10,
			BloomThreshold: 1,
			BloomStrength:  5,
			BloomLevels:    3,
		}
		im, err := dc2.ResolveHDR(s)
		c.Check(err == nil, "below-threshold resolve failed: %v", err)
		m := 1 - math.Exp(-10*0.4)
		wantByte := uint8(math.Round(srgbEncode(m) * 255))
		got := im.NRGBAAt(2, 2)
		c.Check(got.R == wantByte && got.G == wantByte && got.B == wantByte,
			"below-threshold pixel bloomed: %+v want %d", got, wantByte)
	})
}
