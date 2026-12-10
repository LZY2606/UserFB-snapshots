//! The crate promises zero heap allocations while outlining a glyph with the
//! default feature set. This test installs a counting global allocator and
//! asserts that a single `Face::outline_glyph` call — including the pathological
//! `testdata/outline-heavy.ttf` font with its 16k-point sparse-variation glyph
//! and malformed gvar records — performs no allocations at all.

// The test only exercises the variable-fonts path; under a feature-reduced
// build this target compiles to an empty crate.
#![cfg(feature = "variable-fonts")]

use std::alloc::{GlobalAlloc, Layout, System};
use std::sync::atomic::{AtomicU64, Ordering};

use ttf_parser::{Face, GlyphId, OutlineBuilder};

static ALLOCATIONS: AtomicU64 = AtomicU64::new(0);

struct CountingAlloc;

// SAFETY: delegates every allocation to the system allocator after counting.
unsafe impl GlobalAlloc for CountingAlloc {
    #[inline]
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        ALLOCATIONS.fetch_add(1, Ordering::Relaxed);
        unsafe { System.alloc(layout) }
    }

    #[inline]
    unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
        unsafe { System.dealloc(ptr, layout) }
    }

    #[inline]
    unsafe fn realloc(&self, ptr: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
        ALLOCATIONS.fetch_add(1, Ordering::Relaxed);
        unsafe { System.realloc(ptr, layout, new_size) }
    }
}

#[global_allocator]
static COUNTING_ALLOC: CountingAlloc = CountingAlloc;

struct NoopBuilder;

impl OutlineBuilder for NoopBuilder {
    fn move_to(&mut self, _x: f32, _y: f32) {}
    fn line_to(&mut self, _x: f32, _y: f32) {}
    fn quad_to(&mut self, _x1: f32, _y1: f32, _x: f32, _y: f32) {}
    fn curve_to(&mut self, _x1: f32, _y1: f32, _x2: f32, _y2: f32, _x: f32, _y: f32) {}
    fn close(&mut self) {}
}

#[test]
fn outline_glyph_performs_no_heap_allocations() {
    let data = include_bytes!("../testdata/outline-heavy.ttf");
    let mut face = Face::parse(data, 0).expect("parse outline-heavy.ttf");
    let axes: Vec<_> = face.variation_axes().into_iter().collect();

    let instances: Vec<Vec<f32>> = vec![
        axes.iter().map(|a| a.max_value).collect(),
        axes.iter().map(|a| a.min_value).collect(),
        axes.iter()
            .map(|a| (a.def_value + a.max_value) / 2.0)
            .collect(),
    ];

    for instance in &instances {
        for (axis, value) in axes.iter().zip(instance) {
            face.set_variation(axis.tag, *value);
        }

        for gid in 0..face.number_of_glyphs() {
            ALLOCATIONS.store(0, Ordering::Relaxed);
            let mut builder = NoopBuilder;
            let result = face.outline_glyph(GlyphId(gid), &mut builder);
            let allocations = ALLOCATIONS.load(Ordering::Relaxed);
            assert_eq!(
                allocations, 0,
                "outline_glyph(gid={gid}) allocated {allocations} times"
            );
            // The fixture has three glyphs whose tight bbox falls outside i16.
            let _ = result;
        }
    }
}
