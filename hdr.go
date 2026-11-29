package fauxgl

import (
	"errors"
	"image"
	"math"
)

// HDRSettings controls how an HDR render target is resolved into a
// displayable 8-bit image.
type HDRSettings struct {
	// Background is composited under the premultiplied scene. It must be
	// opaque (alpha == 1) with finite, non-negative linear RGB.
	Background Color
	// Exposure is applied as 1 - exp(-Exposure * x). Must be > 0.
	Exposure float64
	// BloomThreshold is the luminance above which pixels feed the bloom
	// pyramid. Must be finite and >= 0.
	BloomThreshold float64
	// BloomStrength scales the reconstructed bloom before it is added back
	// onto the scene. Must be finite and >= 0.
	BloomStrength float64
	// BloomLevels is the maximum number of pyramid levels. Must be >= 1.
	BloomLevels int
}

func (s HDRSettings) validate() error {
	bg := s.Background
	if bg.A != 1 {
		return errors.New("fauxgl: HDR background must be opaque (alpha == 1)")
	}
	if !finiteNonNegative(bg.R) || !finiteNonNegative(bg.G) || !finiteNonNegative(bg.B) {
		return errors.New("fauxgl: HDR background RGB must be finite and non-negative")
	}
	if math.IsNaN(s.Exposure) || math.IsInf(s.Exposure, 0) || s.Exposure <= 0 {
		return errors.New("fauxgl: HDR exposure must be finite and > 0")
	}
	if !finiteNonNegative(s.BloomThreshold) {
		return errors.New("fauxgl: HDR bloom threshold must be finite and non-negative")
	}
	if !finiteNonNegative(s.BloomStrength) {
		return errors.New("fauxgl: HDR bloom strength must be finite and non-negative")
	}
	if s.BloomLevels < 1 {
		return errors.New("fauxgl: HDR bloom levels must be >= 1")
	}
	return nil
}

func finiteNonNegative(x float64) bool {
	return !math.IsNaN(x) && !math.IsInf(x, 0) && x >= 0
}

// EnableHDR switches all drawing and color-clearing operations to a
// floating-point linear HDR target, leaving ColorBuffer untouched. The
// target is initialized with ClearColor. Calling EnableHDR while already
// enabled preserves the current contents.
func (dc *Context) EnableHDR() {
	if dc.hdrEnabled {
		return
	}
	dc.hdrEnabled = true
	dc.hdrBuffer = make([]Color, dc.Width*dc.Height)
	dc.clearHDR(dc.ClearColor)
}

// DisableHDR switches rendering back to the 8-bit ColorBuffer and discards
// the HDR target. Re-enabling HDR afterwards re-initializes the target.
func (dc *Context) DisableHDR() {
	dc.hdrEnabled = false
	dc.hdrBuffer = nil
}

// HDRSnapshot returns a copy of the HDR target as premultiplied linear RGBA
// in row-major order, or nil if HDR is not enabled.
func (dc *Context) HDRSnapshot() []Color {
	if !dc.hdrEnabled {
		return nil
	}
	result := make([]Color, len(dc.hdrBuffer))
	copy(result, dc.hdrBuffer)
	return result
}

func (dc *Context) clearHDR(c Color) {
	p := Color{c.R * c.A, c.G * c.A, c.B * c.A, c.A}
	for i := range dc.hdrBuffer {
		dc.hdrBuffer[i] = p
	}
}

// commitHDR blends or replaces one fragment into the HDR target. The caller
// must hold the pixel's lock and have already rechecked the depth buffer.
func (dc *Context) commitHDR(i int, c Color) {
	if dc.AlphaBlend {
		d := dc.hdrBuffer[i]
		s := 1 - c.A
		dc.hdrBuffer[i] = Color{
			c.R*c.A + d.R*s,
			c.G*c.A + d.G*s,
			c.B*c.A + d.B*s,
			c.A + d.A*s,
		}
	} else {
		dc.hdrBuffer[i] = Color{c.R * c.A, c.G * c.A, c.B * c.A, c.A}
	}
}

// ResolveHDR tone-maps the HDR target into an 8-bit sRGB image. The HDR
// target, depth buffer and previously returned images are left unmodified,
// so repeated resolves with different settings do not accumulate bloom.
func (dc *Context) ResolveHDR(settings HDRSettings) (*image.NRGBA, error) {
	if !dc.hdrEnabled {
		return nil, errors.New("fauxgl: HDR is not enabled")
	}
	if err := settings.validate(); err != nil {
		return nil, err
	}

	w, h := dc.Width, dc.Height

	// composite the premultiplied scene over the opaque background
	snapshot := dc.HDRSnapshot()
	bg := settings.Background
	c := make([]Color, len(snapshot))
	for i, p := range snapshot {
		t := 1 - p.A
		c[i] = Color{p.R + bg.R*t, p.G + bg.G*t, p.B + bg.B*t, 1}
	}

	// reconstruct bloom from the thresholded pyramid
	u := hdrBloom(c, w, h, settings.BloomThreshold, settings.BloomLevels)

	// add bloom, tone map and encode to sRGB bytes
	exposure := settings.Exposure
	strength := settings.BloomStrength
	im := image.NewNRGBA(image.Rect(0, 0, w, h))
	for i, p := range c {
		r := 1 - math.Exp(-exposure*(p.R+strength*u[i].R))
		g := 1 - math.Exp(-exposure*(p.G+strength*u[i].G))
		b := 1 - math.Exp(-exposure*(p.B+strength*u[i].B))
		j := im.PixOffset(i%w, i/w)
		im.Pix[j+0] = uint8(math.Round(srgbEncode(r) * 255))
		im.Pix[j+1] = uint8(math.Round(srgbEncode(g) * 255))
		im.Pix[j+2] = uint8(math.Round(srgbEncode(b) * 255))
		im.Pix[j+3] = 255
	}
	return im, nil
}

// hdrBloom extracts highlights above a luminance threshold from the opaque
// linear image c (w x h) and returns the reconstructed bloom image. The
// highlight pyramid is downsampled with true area weights and rebuilt from
// the smallest level as Ui = (Di + bilinear(Ui+1)) / 2.
func hdrBloom(c []Color, w, h int, threshold float64, levels int) []Color {
	// extract highlights above the threshold
	d := make([]Color, len(c))
	for i, p := range c {
		l := 0.2126*p.R + 0.7152*p.G + 0.0722*p.B
		if l <= 0 {
			continue
		}
		f := math.Max(l-threshold, 0) / l
		d[i] = Color{p.R * f, p.G * f, p.B * f, 0}
	}

	// build the pyramid, halving both dimensions with ceil(n/2) until the
	// requested number of levels or a 1x1 image is reached
	pyramid := [][]Color{d}
	ws := []int{w}
	hs := []int{h}
	for len(pyramid) < levels {
		pw, ph := ws[len(ws)-1], hs[len(hs)-1]
		if pw == 1 && ph == 1 {
			break
		}
		nw, nh := (pw+1)/2, (ph+1)/2
		pyramid = append(pyramid, hdrDownsample(pyramid[len(pyramid)-1], pw, ph, nw, nh))
		ws = append(ws, nw)
		hs = append(hs, nh)
	}

	// reconstruct from the smallest level
	u := pyramid[len(pyramid)-1]
	for i := len(pyramid) - 2; i >= 0; i-- {
		up := hdrUpsampleBilinear(u, ws[i+1], hs[i+1], ws[i], hs[i])
		next := make([]Color, len(up))
		for j, p := range up {
			q := pyramid[i][j]
			next[j] = Color{(q.R + p.R) / 2, (q.G + p.G) / 2, (q.B + p.B) / 2, 0}
		}
		u = next
	}
	return u
}

// hdrDownsample averages a sw x sh image down to dw x dh. Each destination
// pixel covers an equal rectangular region of the source and each source
// pixel contributes in proportion to its true overlap area with that
// region, so odd sizes are handled without padding or replication.
func hdrDownsample(src []Color, sw, sh, dw, dh int) []Color {
	dst := make([]Color, dw*dh)
	for y := 0; y < dh; y++ {
		y0 := float64(y) * float64(sh) / float64(dh)
		y1 := float64(y+1) * float64(sh) / float64(dh)
		sy0 := int(math.Floor(y0))
		sy1 := int(math.Ceil(y1))
		for x := 0; x < dw; x++ {
			x0 := float64(x) * float64(sw) / float64(dw)
			x1 := float64(x+1) * float64(sw) / float64(dw)
			sx0 := int(math.Floor(x0))
			sx1 := int(math.Ceil(x1))
			var acc Color
			for sy := sy0; sy < sy1; sy++ {
				oy := math.Min(y1, float64(sy)+1) - math.Max(y0, float64(sy))
				if oy <= 0 {
					continue
				}
				for sx := sx0; sx < sx1; sx++ {
					ox := math.Min(x1, float64(sx)+1) - math.Max(x0, float64(sx))
					if ox <= 0 {
						continue
					}
					w := ox * oy
					p := src[sy*sw+sx]
					acc.R += p.R * w
					acc.G += p.G * w
					acc.B += p.B * w
					acc.A += p.A * w
				}
			}
			area := (x1 - x0) * (y1 - y0)
			dst[y*dw+x] = Color{acc.R / area, acc.G / area, acc.B / area, acc.A / area}
		}
	}
	return dst
}

// hdrUpsampleBilinear resamples a sw x sh image to dw x dh using bilinear
// interpolation with normalized texel-center alignment and clamped edges.
func hdrUpsampleBilinear(src []Color, sw, sh, dw, dh int) []Color {
	dst := make([]Color, dw*dh)
	for y := 0; y < dh; y++ {
		fy := Clamp((float64(y)+0.5)*float64(sh)/float64(dh)-0.5, 0, float64(sh-1))
		y0 := int(fy)
		y1 := y0 + 1
		if y1 > sh-1 {
			y1 = sh - 1
		}
		ty := fy - float64(y0)
		for x := 0; x < dw; x++ {
			fx := Clamp((float64(x)+0.5)*float64(sw)/float64(dw)-0.5, 0, float64(sw-1))
			x0 := int(fx)
			x1 := x0 + 1
			if x1 > sw-1 {
				x1 = sw - 1
			}
			tx := fx - float64(x0)
			c00 := src[y0*sw+x0]
			c01 := src[y0*sw+x1]
			c10 := src[y1*sw+x0]
			c11 := src[y1*sw+x1]
			top := c00.Lerp(c01, tx)
			bottom := c10.Lerp(c11, tx)
			dst[y*dw+x] = top.Lerp(bottom, ty)
		}
	}
	return dst
}

// srgbEncode applies the standard sRGB piecewise transfer function to a
// linear channel value in [0, 1].
func srgbEncode(c float64) float64 {
	c = Clamp(c, 0, 1)
	if c <= 0.0031308 {
		return 12.92 * c
	}
	return 1.055*math.Pow(c, 1/2.4) - 0.055
}
