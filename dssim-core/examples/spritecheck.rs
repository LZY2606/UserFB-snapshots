//! Sprite export regression check.
//!
//! Generates a deterministic set of small semi-transparent grayscale sprites,
//! stores each one in the pixel formats our asset exporters produce, and compares
//! the copies of the same sprite against each other. Then times a batch run.
//!
//!     cargo run --release -p dssim-core --example spritecheck [count]
use dssim_core::*;
use imgref::Img;
use rgb::alt::GrayAlpha;
use rgb::{RGBA16, RGBA8};
use std::time::Instant;

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 { let mut x = self.0; x ^= x << 13; x ^= x >> 7; x ^= x << 17; self.0 = x; x }
    fn unit(&mut self) -> f32 { (self.next() >> 40) as f32 / (1u64 << 24) as f32 }
}

struct Sprite { w: usize, h: usize, px: Vec<(u8, u8)> }

fn make_sprite(r: &mut Rng) -> Sprite {
    let w = 16 + (r.next() % 32) as usize;
    let h = 16 + (r.next() % 32) as usize;
    let base = r.unit();
    let (cx, cy) = (r.unit() * w as f32, r.unit() * h as f32);
    let px = (0..w * h).map(|i| {
        let (x, y) = ((i % w) as f32, (i / w) as f32);
        let d = (((x - cx) / w as f32).powi(2) + ((y - cy) / h as f32).powi(2)).sqrt();
        let a = (1.2 - 2.0 * d).clamp(0.0, 1.0);
        let g = (base * 0.8 + 0.2 * ((i * 7) % 13) as f32 / 12.0).clamp(0.0, 1.0);
        ((g * 255.0).round() as u8, (a * 255.0).round() as u8)
    }).collect();
    Sprite { w, h, px }
}

fn create<P>(d: &Dssim, px: &[P], w: usize, h: usize) -> DssimImage<f32> where [P]: ToRGBAPLU {
    d.create_image(&Img::new(px.to_rgbaplu(), w, h)).unwrap()
}

fn main() {
    let count: usize = std::env::args().nth(1).and_then(|s| s.parse().ok()).unwrap_or(200);
    let d = Dssim::new();
    let mut r = Rng(0x5eed_1234);
    let sprites: Vec<Sprite> = (0..count).map(|_| make_sprite(&mut r)).collect();

    let forms = ["gray+alpha 8-bit", "gray+alpha 16-bit", "RGBA 8-bit", "RGBA 16-bit"];
    let mut worst = vec![0f64; forms.len()];
    let mut sum = vec![0f64; forms.len()];
    let mut nonzero = vec![0usize; forms.len()];
    let start = Instant::now();
    for s in &sprites {
        let (w, h) = (s.w, s.h);
        let rgba8: Vec<RGBA8> = s.px.iter().map(|&(g, a)| RGBA8::new(g, g, g, a)).collect();
        let reference = create(&d, &rgba8, w, h);
        let copies = [
            create(&d, &s.px.iter().map(|&(g, a)| GrayAlpha(g, a)).collect::<Vec<_>>(), w, h),
            create(&d, &s.px.iter().map(|&(g, a)| GrayAlpha(g as u16 * 257, a as u16 * 257)).collect::<Vec<_>>(), w, h),
            create(&d, &rgba8, w, h),
            create(&d, &s.px.iter().map(|&(g, a)| RGBA16::new(g as u16 * 257, g as u16 * 257, g as u16 * 257, a as u16 * 257)).collect::<Vec<_>>(), w, h),
        ];
        for (i, c) in copies.iter().enumerate() {
            let v = f64::from(d.compare(&reference, c).0);
            sum[i] += v;
            worst[i] = worst[i].max(v);
            if v != 0.0 { nonzero[i] += 1; }
        }
    }
    let elapsed = start.elapsed();

    println!("{count} sprites, each stored in {} formats, compared against its RGBA 8-bit copy", forms.len());
    println!("(the pixels are the same in every format, so every score should be 0)");
    for i in 0..forms.len() {
        println!("  {:<18} nonzero {:>4}/{count}  mean {:.6}  worst {:.6}", forms[i], nonzero[i], sum[i] / count as f64, worst[i]);
    }
    println!("batch time: {:.1} ms ({:.3} ms per sprite, {} format copies + reference each)",
        elapsed.as_secs_f64() * 1e3, elapsed.as_secs_f64() * 1e3 / count as f64, forms.len());
}
