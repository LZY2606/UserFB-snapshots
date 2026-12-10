use ttf_parser::{Face, GlyphId, OutlineBuilder};

static VARIABLE: &[u8] = include_bytes!("../fonts/colr_1_variable.ttf");

// The task's pathological fixtures live in the crate-level `testdata/`
// directory (a 16k-point glyph whose gvar tuple references only its two end
// points, plus several deliberately malformed point-number records).
static OUTLINE_HEAVY: &[u8] = include_bytes!("../../testdata/outline-heavy.ttf");
static SAMPLE_VAR: &[u8] = include_bytes!("../../testdata/sample-var.ttf");

// Mirrors the hashing builder in `examples/var-outline.rs`: it folds every
// emitted segment tag and every f32 coordinate bit, plus the returned
// bounding box, so a change in any coordinate, segment or `None` result
// moves the checksum. The constants are the checksums produced by the
// pre-optimization implementation and must remain bit-identical.
struct GoldenHasher(u64);

impl GoldenHasher {
    fn put(&mut self, v: f32) {
        self.0 ^= u64::from(v.to_bits());
        self.0 = self.0.wrapping_mul(0x100000001b3);
    }
}

impl OutlineBuilder for GoldenHasher {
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

/// Outlines every glyph at the same three instances as `examples/var-outline.rs`
/// (all axes at max, at min, and at `(default + max) / 2`) and returns the
/// folded checksum together with the number of `None` outline results.
fn golden_checksum(data: &[u8]) -> (u64, u32) {
    let mut face = Face::parse(data, 0).unwrap();
    let axes: Vec<_> = face.variation_axes().into_iter().collect();
    let instances: Vec<Vec<f32>> = vec![
        axes.iter().map(|a| a.max_value).collect(),
        axes.iter().map(|a| a.min_value).collect(),
        axes.iter()
            .map(|a| (a.def_value + a.max_value) / 2.0)
            .collect(),
    ];

    let mut h = GoldenHasher(0xcbf29ce484222325);
    let mut empty = 0u32;
    for inst in &instances {
        for (a, v) in axes.iter().zip(inst) {
            face.set_variation(a.tag, *v).unwrap();
        }
        for gid in 0..face.number_of_glyphs() {
            match face.outline_glyph(GlyphId(gid), &mut h) {
                Some(r) => {
                    for v in [r.x_min, r.y_min, r.x_max, r.y_max] {
                        h.put(f32::from(v));
                    }
                }
                None => empty += 1,
            }
        }
    }
    (h.0, empty)
}

#[test]
fn outline_heavy_keeps_bit_exact_golden_output() {
    let (checksum, empty) = golden_checksum(OUTLINE_HEAVY);
    assert_eq!(checksum, 0xc68d5413b779a66f);
    assert_eq!(empty, 3);
}

#[test]
fn sample_variable_keeps_bit_exact_golden_output() {
    let (checksum, empty) = golden_checksum(SAMPLE_VAR);
    assert_eq!(checksum, 0x5122bb27a0a841e0);
    assert_eq!(empty, 3);
}

// Counts emitted segments; the shape does not matter here, only that outlining ran.
#[derive(Default)]
struct SegmentCounter(usize);

impl OutlineBuilder for SegmentCounter {
    fn move_to(&mut self, _: f32, _: f32) {
        self.0 += 1;
    }

    fn line_to(&mut self, _: f32, _: f32) {
        self.0 += 1;
    }

    fn quad_to(&mut self, _: f32, _: f32, _: f32, _: f32) {
        self.0 += 1;
    }

    fn curve_to(&mut self, _: f32, _: f32, _: f32, _: f32, _: f32, _: f32) {
        self.0 += 1;
    }

    fn close(&mut self) {}
}

fn outline_every_glyph(face: &Face) -> usize {
    let mut counter = SegmentCounter::default();
    for id in 0..face.number_of_glyphs() {
        face.outline_glyph(GlyphId(id), &mut counter);
    }

    counter.0
}

// Regression test for https://github.com/harfbuzz/ttf-parser/issues/205. Applying a variation
// is what reaches `parse_variation_tuples`, which is where the struct-size `debug_assert!`
// used to sit; nothing else in the suite outlines a `gvar` glyph, so the whole path was
// uncovered and the assert only ever fired in downstream applications.
#[test]
fn applying_a_variation_outlines_glyphs_from_gvar() {
    let mut face = Face::parse(VARIABLE, 0).unwrap();
    let unvaried = outline_every_glyph(&face);

    let axis = face.variation_axes().get(0).unwrap().tag;
    face.set_variation(axis, 0.7).unwrap();

    assert_eq!(unvaried, 1270);
    assert_eq!(outline_every_glyph(&face), 1270);
}
