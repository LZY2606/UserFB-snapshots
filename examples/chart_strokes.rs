use std::time::Instant;
use tiny_skia::*;

// A dashboard-like scene: many thin, anti-aliased series lines and curves.
// Renders the same geometry a few ways and reports how long each takes.

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> f32 {
        self.0 = self
            .0
            .wrapping_mul(6364136223846793005)
            .wrapping_add(1442695040888963407);
        ((self.0 >> 40) as f32) / (1u64 << 24) as f32
    }
}

const W: u32 = 1200;
const H: u32 = 800;

fn build_scene() -> Vec<(Path, f32, [u8; 3])> {
    let mut rng = Rng(0x5eed);
    let mut items = Vec::new();

    // Time series as polylines.
    for _ in 0..60 {
        let mut pb = PathBuilder::new();
        let mut y = rng.next() * H as f32;
        pb.move_to(0.0, y);
        for i in 1..240 {
            y = (y + (rng.next() - 0.5) * 24.0).clamp(0.0, H as f32);
            pb.line_to(i as f32 * W as f32 / 239.0, y);
        }
        let width = 1.5 + rng.next() * 2.5;
        let color = [
            (rng.next() * 255.0) as u8,
            (rng.next() * 255.0) as u8,
            (rng.next() * 255.0) as u8,
        ];
        items.push((pb.finish().unwrap(), width, color));
    }

    // Smoothed curves.
    for _ in 0..240 {
        let mut pb = PathBuilder::new();
        pb.move_to(rng.next() * W as f32, rng.next() * H as f32);
        for _ in 0..4 {
            pb.cubic_to(
                rng.next() * W as f32,
                rng.next() * H as f32,
                rng.next() * W as f32,
                rng.next() * H as f32,
                rng.next() * W as f32,
                rng.next() * H as f32,
            );
        }
        let width = 1.5 + rng.next() * 2.5;
        let color = [
            (rng.next() * 255.0) as u8,
            (rng.next() * 255.0) as u8,
            (rng.next() * 255.0) as u8,
        ];
        items.push((pb.finish().unwrap(), width, color));
    }

    items
}

fn render(scene: &[(Path, f32, [u8; 3])], alpha: u8, anti_alias: bool) -> Pixmap {
    let mut pixmap = Pixmap::new(W, H).unwrap();
    pixmap.fill(Color::WHITE);
    let mut paint = Paint::default();
    paint.anti_alias = anti_alias;
    for (path, width, c) in scene {
        paint.set_color_rgba8(c[0], c[1], c[2], alpha);
        let stroke = Stroke {
            width: *width,
            ..Stroke::default()
        };
        pixmap.stroke_path(path, &paint, &stroke, Transform::identity(), None);
    }
    pixmap
}

fn time_ms(scene: &[(Path, f32, [u8; 3])], alpha: u8, anti_alias: bool) -> (f64, Pixmap) {
    let mut best = f64::MAX;
    let mut out = None;
    for _ in 0..5 {
        let t = Instant::now();
        let p = render(scene, alpha, anti_alias);
        best = best.min(t.elapsed().as_secs_f64() * 1000.0);
        out = Some(p);
    }
    (best, out.unwrap())
}

fn main() {
    let scene = build_scene();
    let (aliased_ms, _) = time_ms(&scene, 140, false);
    let (opaque_ms, _) = time_ms(&scene, 255, true);
    let (translucent_ms, pixmap) = time_ms(&scene, 140, true);
    println!("paths: {}", scene.len());
    println!("translucent, no AA:  {:8.2} ms", aliased_ms);
    println!("opaque, AA:          {:8.2} ms", opaque_ms);
    println!("translucent, AA:     {:8.2} ms", translucent_ms);
    pixmap.save_png("chart_strokes.png").unwrap();
}
