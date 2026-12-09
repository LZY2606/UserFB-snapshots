use crate::image::{RGBAPLU, RGBLU};
use rgb::alt::*;
use rgb::*;
use std::sync::OnceLock;

/// See `GammaPixel` & `ToRGBAPLU`
#[doc(hidden)]
pub trait GammaComponent {
    type Lut;
    fn max_value() -> usize;
    fn to_linear(&self, lut: &Self::Lut) -> f32;
    fn make_lut() -> Self::Lut;
}

/// Process-wide cached gamma LUTs. `make_lut()` keeps its exact public
/// signature (an owned LUT is still returned), but is backed by a lazily
/// initialized static table so that converting a batch of many small
/// bitmaps doesn't rebuild a 65 536-entry LUT — tens of thousands of
/// `powf` evaluations — for every single image.
static GAMMA_LUT_U8: OnceLock<[f32; 256]> = OnceLock::new();
static GAMMA_LUT_U16: OnceLock<[f32; 65536]> = OnceLock::new();

/// Downsampling should be done in linear RGB color space.
///
/// Used by `ToRGBAPLU`
///
/// This trait provides gamma to linear conversion via lookup table,
/// and there's implementation for sRGB for common RGB types.
#[doc(hidden)]
pub trait GammaPixel {
    type Component: GammaComponent;
    type Output;

    fn to_linear(&self, gamma_lut: &<Self::Component as GammaComponent>::Lut) -> Self::Output;

    #[inline(always)]
    #[must_use]
    fn make_lut() -> <Self::Component as GammaComponent>::Lut {
        <Self::Component as GammaComponent>::make_lut()
    }
}

#[inline]
fn to_linear(s: f32) -> f32 {
    if s <= 0.04045 {
        s / 12.92
    } else {
        ((s + 0.055) / 1.055).powf(2.4)
    }
}

/// RGBA Premultiplied Linear-light Unit scale
///
/// Convenience function `.to_rgbaplu()` to convert RGBA bitmaps to a format useful for DSSIM.
pub trait ToRGBAPLU {
    /// Convert with alpha channel preserved
    fn to_rgbaplu(&self) -> Vec<RGBAPLU>;
    /// Discard alpha channel, if any
    fn to_rgblu(&self) -> Vec<RGBLU>;
}

impl GammaComponent for u8 {
    type Lut = [f32; 256];
    fn max_value() -> usize { 255 }
    #[inline(always)]
    fn to_linear(&self, lut: &Self::Lut) -> f32 {
        lut[*self as usize]
    }

    #[inline]
    fn make_lut() -> Self::Lut {
        *GAMMA_LUT_U8.get_or_init(|| {
            let mut out = [0.; 256];
            for (i, o) in out.iter_mut().enumerate() {
                *o = to_linear(i as f32 / f32::from(Self::MAX));
            }
            out
        })
    }
}

impl GammaComponent for u16 {
    type Lut = [f32; 65536];

    fn max_value() -> usize { 65535 }

    #[inline(always)]
    fn to_linear(&self, lut: &Self::Lut) -> f32 {
        lut[*self as usize]
    }

    #[inline]
    fn make_lut() -> Self::Lut {
        *GAMMA_LUT_U16.get_or_init(|| {
            let mut out = [0.; 65536];
            for (i, o) in out.iter_mut().enumerate() {
                *o = to_linear(i as f32 / f32::from(Self::MAX));
            }
            out
        })
    }
}

impl<M> GammaPixel for RGBA<M> where M: Clone + Into<f32> + GammaComponent {
    type Component = M;
    type Output = RGBAPLU;
    #[inline]
    fn to_linear(&self, gamma_lut: &M::Lut) -> RGBAPLU {
        let a_unit = self.a.clone().into() / M::max_value() as f32;
        RGBAPLU {
            r: self.r.to_linear(gamma_lut) * a_unit,
            g: self.g.to_linear(gamma_lut) * a_unit,
            b: self.b.to_linear(gamma_lut) * a_unit,
            a: a_unit,
        }
    }
}

impl<M> GammaPixel for BGRA<M> where M: Clone + Into<f32> + GammaComponent {
    type Component = M;
    type Output = RGBAPLU;

    #[inline]
    fn to_linear(&self, gamma_lut: &M::Lut) -> RGBAPLU {
        let a_unit = self.a.clone().into() / M::max_value() as f32;
        RGBAPLU {
            r: self.r.to_linear(gamma_lut) * a_unit,
            g: self.g.to_linear(gamma_lut) * a_unit,
            b: self.b.to_linear(gamma_lut) * a_unit,
            a: a_unit,
        }
    }
}

impl<M> GammaPixel for RGB<M> where M: GammaComponent {
    type Component = M;
    type Output = RGBAPLU;
    #[inline]
    fn to_linear(&self, gamma_lut: &M::Lut) -> RGBAPLU {
        RGBAPLU {
            r: self.r.to_linear(gamma_lut),
            g: self.g.to_linear(gamma_lut),
            b: self.b.to_linear(gamma_lut),
            a: 1.0,
        }
    }
}

impl<M> GammaPixel for BGR<M> where M: GammaComponent {
    type Component = M;
    type Output = RGBAPLU;

    #[inline]
    fn to_linear(&self, gamma_lut: &M::Lut) -> RGBAPLU {
        RGBAPLU {
            r: self.r.to_linear(gamma_lut),
            g: self.g.to_linear(gamma_lut),
            b: self.b.to_linear(gamma_lut),
            a: 1.0,
        }
    }
}

impl<M> GammaPixel for GrayAlpha<M> where M: Copy + Clone + Into<f32> + GammaComponent {
    type Component = M;
    type Output = RGBAPLU;

    fn to_linear(&self, gamma_lut: &M::Lut) -> RGBAPLU {
        // `value()` is the grayscale component; `.a` is alpha. The grayscale
        // must be gamma-decoded through the LUT like every other color
        // component, and only then premultiplied by alpha.
        let g = self.value().to_linear(gamma_lut);
        let a_unit = self.a.into() / M::max_value() as f32;
        RGBAPLU {
            r: g * a_unit,
            g: g * a_unit,
            b: g * a_unit,
            a: a_unit,
        }
    }
}

impl<M> GammaPixel for M where M: GammaComponent {
    type Component = M;
    type Output = f32;

    #[inline(always)]
    fn to_linear(&self, gamma_lut: &M::Lut) -> f32 {
        self.to_linear(gamma_lut)
    }
}

impl<M> GammaPixel for Gray<M> where M: Copy + GammaComponent {
    type Component = M;
    type Output = RGBAPLU;

    #[inline(always)]
    fn to_linear(&self, gamma_lut: &M::Lut) -> RGBAPLU {
        let g = self.value().to_linear(gamma_lut);
        RGBAPLU { r: g, g, b: g, a: 1.0 }
    }
}

impl<P> ToRGBAPLU for [P] where P: GammaPixel<Output=RGBAPLU> {
    fn to_rgbaplu(&self) -> Vec<RGBAPLU> {
        let gamma_lut = P::make_lut();
        self.iter().map(|px| px.to_linear(&gamma_lut)).collect()
    }

    fn to_rgblu(&self) -> Vec<RGBLU> {
        let gamma_lut = P::make_lut();
        self.iter().map(|px| px.to_linear(&gamma_lut).rgb()).collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use rgb::alt::GrayAlpha;
    use rgb::{RGBA16, RGBA8};

    /// The same logical pixel must convert identically no matter how it is
    /// stored. This is the regression test for the bug where `GrayAlpha`
    /// mistook the grayscale component for alpha and skipped its gamma
    /// decode.
    #[test]
    fn gray_alpha_matches_rgba() {
        for &(g, a) in &[(0u8, 0u8), (1, 200), (30, 128), (127, 255), (200, 64), (255, 255)] {
            let ga = [GrayAlpha(g, a)].to_rgbaplu();
            let rgba = [RGBA8::new(g, g, g, a)].to_rgbaplu();
            assert_eq!(ga[0], rgba[0], "u8 GrayAlpha({g},{a}) != RGBA");

            // 8-bit and 16-bit encodings of the same level must agree too.
            let ga16 = [GrayAlpha(g as u16 * 257, a as u16 * 257)].to_rgbaplu();
            let rgba16 = [RGBA16::new(g as u16 * 257, g as u16 * 257, g as u16 * 257, a as u16 * 257)].to_rgbaplu();
            assert_eq!(ga16[0], rgba16[0], "u16 GrayAlpha != RGBA");
            assert_eq!(ga[0], ga16[0], "u8 vs u16 GrayAlpha diverged");
        }
    }

    /// Grayscale must be gamma-decoded (it is a color component), and the
    /// result must be premultiplied by a *separate* alpha.
    #[test]
    fn gray_alpha_gamma_and_premultiply() {
        let g = 64u8;
        let a = 128u8;
        let out = [GrayAlpha(g, a)].to_rgbaplu()[0];
        let expected_color = to_linear(g as f32 / 255.0);
        let a_unit = a as f32 / 255.0;

        assert!((out.a - a_unit).abs() < 1e-7, "alpha must come from .a, got {}", out.a);
        for c in [out.r, out.g, out.b] {
            assert!((c - expected_color * a_unit).abs() < 1e-7);
        }
        // A fully opaque mid-gray must not be squashed toward black by alpha.
        let opaque = [GrayAlpha(127u8, 255u8)].to_rgbaplu()[0];
        assert!((opaque.a - 1.0).abs() < 1e-7);
        assert!(opaque.r > 0.1, "opaque gray must keep its linear brightness");
    }
}
