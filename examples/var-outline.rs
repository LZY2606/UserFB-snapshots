//! Outlines every glyph of a variable font at a few instances and reports
//! how long it took, plus a checksum of the produced outlines.
//!
//! cargo run --release --example var-outline -- testdata/*.ttf

use std::time::Instant;

struct Hasher(u64);

impl Hasher {
    fn put(&mut self, v: f32) {
        self.0 ^= u64::from(v.to_bits());
        self.0 = self.0.wrapping_mul(0x100000001b3);
    }
}

impl ttf_parser::OutlineBuilder for Hasher {
    fn move_to(&mut self, x: f32, y: f32) {
        self.put(1.0);
        self.put(x);
        self.put(y);
    }
    fn line_to(&mut self, x: f32, y: f32) {
        self.put(2.0);
        self.put(x);
        self.put(y);
    }
    fn quad_to(&mut self, x1: f32, y1: f32, x: f32, y: f32) {
        self.put(3.0);
        self.put(x1);
        self.put(y1);
        self.put(x);
        self.put(y);
    }
    fn curve_to(&mut self, x1: f32, y1: f32, x2: f32, y2: f32, x: f32, y: f32) {
        self.put(4.0);
        for v in [x1, y1, x2, y2, x, y] {
            self.put(v);
        }
    }
    fn close(&mut self) {
        self.put(5.0);
    }
}

fn main() {
    let paths: Vec<String> = std::env::args().skip(1).collect();
    if paths.is_empty() {
        eprintln!("usage: var-outline FONT...");
        std::process::exit(2);
    }

    println!("{:<24} {:>7} {:>9} {:>12}  {}", "font", "glyphs", "ms", "empty", "checksum");
    for path in paths {
        let data = std::fs::read(&path).expect("read font");
        let name = std::path::Path::new(&path)
            .file_name()
            .unwrap()
            .to_string_lossy()
            .into_owned();
        let mut face = match ttf_parser::Face::parse(&data, 0) {
            Ok(f) => f,
            Err(e) => {
                println!("{:<24} parse error: {}", name, e);
                continue;
            }
        };

        let axes: Vec<_> = face.variation_axes().into_iter().collect();
        let mut instances: Vec<Vec<f32>> = vec![axes.iter().map(|a| a.max_value).collect()];
        instances.push(axes.iter().map(|a| a.min_value).collect());
        instances.push(
            axes.iter()
                .map(|a| (a.def_value + a.max_value) / 2.0)
                .collect(),
        );

        let mut h = Hasher(0xcbf29ce484222325);
        let mut empty = 0u32;
        let start = Instant::now();
        for inst in &instances {
            for (a, v) in axes.iter().zip(inst) {
                face.set_variation(a.tag, *v);
            }
            for gid in 0..face.number_of_glyphs() {
                match face.outline_glyph(ttf_parser::GlyphId(gid), &mut h) {
                    Some(r) => {
                        for v in [r.x_min, r.y_min, r.x_max, r.y_max] {
                            h.put(f32::from(v));
                        }
                    }
                    None => empty += 1,
                }
            }
        }
        let ms = start.elapsed().as_secs_f64() * 1000.0;
        println!(
            "{:<24} {:>7} {:>9.1} {:>12}  {:016x}",
            name,
            face.number_of_glyphs(),
            ms,
            empty,
            h.0
        );
    }
}
