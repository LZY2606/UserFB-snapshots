// Copyright 2006 The Android Open Source Project
// Copyright 2020 Yevhenii Reizner
//
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

//! Anti-aliased scan conversion blitter backed by a dense coverage buffer.
//!
//! The original `SuperBlitter` stores the 4x supersampled coverage of a
//! destination scanline in the run-length encoded `AlphaRuns`. Splitting and
//! walking that RLE on every supersampled span dominates the cost of
//! anti-aliased rendering. This blitter keeps the *exact* same supersampling
//! math (same partial-alpha weights, same per-row `max_value`, same overflow
//! clamping and wrapping accumulation) but writes the coverage directly into
//! a byte-per-output-pixel buffer, indexed by the destination pixel column.
//!
//! The edge walker emits supersampled spans in ascending x order, so only the
//! leftmost/rightmost dirty columns have to be remembered. At the end of a
//! scanline the contiguous coverage slice is handed to the wrapped blitter
//! through `blit_coverage_h`, which blends it directly (zero columns are
//! skipped). Every produced pixel is identical to the RLE implementation.

use core::convert::TryFrom;

use alloc::vec;
use alloc::vec::Vec;

use crate::LengthU32;

use crate::blitter::Blitter;
use crate::color::AlphaU8;
use crate::geom::{IntRectExt, ScreenIntRect};

/// controls how much we super-sample (when we use that scan conversion)
const SUPERSAMPLE_SHIFT: u32 = 2;

const SHIFT: u32 = SUPERSAMPLE_SHIFT;
const SCALE: u32 = 1 << SHIFT;
const MASK: u32 = SCALE - 1;

struct BaseCoverageBlitter<'a> {
    real_blitter: &'a mut dyn Blitter,

    /// Current y coordinate, in destination coordinates.
    curr_iy: i32,
    /// Widest row of region to be blitted, in destination coordinates.
    width: LengthU32,
    /// Leftmost x coordinate in any row, in destination coordinates.
    left: u32,
    /// Leftmost x coordinate in any row, in supersampled coordinates.
    super_left: u32,

    /// Current y coordinate in supersampled coordinates.
    curr_y: i32,
    /// Initial y coordinate (top of bounds).
    top: i32,
}

impl<'a> BaseCoverageBlitter<'a> {
    fn new(
        bounds: &crate::IntRect,
        clip_rect: &ScreenIntRect,
        blitter: &'a mut dyn Blitter,
    ) -> Option<Self> {
        let sect = bounds
            .intersect(&clip_rect.to_int_rect())?
            .to_screen_int_rect()?;
        Some(BaseCoverageBlitter {
            real_blitter: blitter,
            curr_iy: sect.top() as i32 - 1,
            width: sect.width_safe(),
            left: sect.left(),
            super_left: sect.left() << SHIFT,
            curr_y: (sect.top() << SHIFT) as i32 - 1,
            top: sect.top() as i32,
        })
    }
}

pub(crate) struct CoverageSuperBlitter<'a> {
    base: BaseCoverageBlitter<'a>,
    /// Accumulated coverage for the current destination scanline.
    coverage: Vec<AlphaU8>,
    /// Leftmost (inclusive) and rightmost (exclusive) dirty coverage columns.
    dirty_lo: usize,
    dirty_hi: usize,
    has_coverage: bool,
}

impl<'a> CoverageSuperBlitter<'a> {
    pub(crate) fn new(
        bounds: &crate::IntRect,
        clip_rect: &ScreenIntRect,
        blitter: &'a mut dyn Blitter,
    ) -> Option<Self> {
        let base = BaseCoverageBlitter::new(bounds, clip_rect, blitter)?;
        let runs_width = base.width;
        Some(CoverageSuperBlitter {
            base,
            coverage: vec![0; (runs_width.get() + 1) as usize],
            dirty_lo: 0,
            dirty_hi: 0,
            has_coverage: false,
        })
    }

    #[inline(always)]
    fn mark(&mut self, x: usize) {
        if !self.has_coverage {
            self.has_coverage = true;
            self.dirty_lo = x;
            self.dirty_hi = x + 1;
        } else {
            if x < self.dirty_lo {
                self.dirty_lo = x;
            }
            if x + 1 > self.dirty_hi {
                self.dirty_hi = x + 1;
            }
        }
    }

    /// Add `alpha` to the coverage of pixel column `x`, clamping 256 to 255,
    /// mirroring `AlphaRuns` start/middle accumulation exactly.
    #[inline(always)]
    fn add_clamped(&mut self, x: usize, alpha: AlphaU8) {
        if alpha == 0 {
            return;
        }

        self.mark(x);
        let tmp = u16::from(self.coverage[x]) + u16::from(alpha);
        debug_assert!(tmp <= 256);
        self.coverage[x] = (tmp - (tmp >> 8)) as u8;
    }

    /// Add `alpha` with a plain wrapping `+=`, mirroring the `AlphaRuns`
    /// stop-pixel update (which cannot overflow by construction).
    #[inline(always)]
    fn add_plain(&mut self, x: usize, alpha: AlphaU8) {
        if alpha == 0 {
            return;
        }

        self.mark(x);
        self.coverage[x] = self.coverage[x].wrapping_add(alpha);
    }

    /// Once `coverage` contains a complete destination scanline, flush() blits
    /// it out through the wrapped blitter as a dense per-pixel coverage row.
    fn flush(&mut self) {
        if self.base.curr_iy < self.base.top || !self.has_coverage {
            return;
        }

        let lo = self.dirty_lo;
        let hi = self.dirty_hi;
        debug_assert!(lo < hi && hi <= self.base.width.get() as usize);

        // Columns outside the dirty span still hold the zero value they were
        // reset to, so the contiguous slice is a valid dense coverage row.
        self.base.real_blitter.blit_coverage_h(
            self.base.left + lo as u32,
            u32::try_from(self.base.curr_iy).unwrap(),
            &self.coverage[lo..hi],
        );

        // Reset the span for the next scanline.
        for c in &mut self.coverage[lo..hi] {
            *c = 0;
        }
        self.has_coverage = false;
        self.dirty_lo = 0;
        self.dirty_hi = 0;

        self.base.curr_iy = self.base.top - 1;
    }
}

impl Drop for CoverageSuperBlitter<'_> {
    fn drop(&mut self) {
        self.flush();
    }
}

impl Blitter for CoverageSuperBlitter<'_> {
    /// Blits a row of pixels, with location and width specified
    /// in supersampled coordinates.
    fn blit_h(&mut self, mut x: u32, y: u32, mut width: LengthU32) {
        let iy = (y >> SHIFT) as i32;
        debug_assert!(iy >= self.base.curr_iy);

        // hack, until I figure out why my cubics (I think) go beyond the bounds
        match x.checked_sub(self.base.super_left) {
            Some(n) => x = n,
            None => {
                width = LengthU32::new(x + width.get()).unwrap();
                x = 0;
            }
        }

        debug_assert!(y as i32 >= self.base.curr_y);
        if self.base.curr_y != y as i32 {
            self.base.curr_y = y as i32;
        }

        if iy != self.base.curr_iy {
            // new scanline
            self.flush();
            self.base.curr_iy = iy;
        }

        let start = x;
        let stop = x + width.get();

        debug_assert!(stop > start);
        // integer-pixel-aligned ends of blit, rounded out
        let mut fb = start & MASK;
        let fe = stop & MASK;
        let mut n: i32 = (stop as i32 >> SHIFT) - (start as i32 >> SHIFT) - 1;

        let max_value = u8::try_from((1 << (8 - SHIFT)) - (((y & MASK) + 1) >> SHIFT)).unwrap();
        let first_pixel = (start >> SHIFT) as usize;

        if n < 0 {
            // The whole span falls inside a single output pixel column.
            fb = fe - fb;
            self.add_clamped(first_pixel, coverage_to_partial_alpha(fb));
            return;
        }

        let mut pixel = first_pixel;
        if fb != 0 {
            self.add_clamped(pixel, coverage_to_partial_alpha(SCALE - fb));
            pixel += 1;
        } else {
            n += 1;
        }

        for _ in 0..n {
            self.add_clamped(pixel, max_value);
            pixel += 1;
        }

        if fe != 0 {
            self.add_plain(pixel, coverage_to_partial_alpha(fe));
        }
    }
}

// coverage_to_partial_alpha() mirrors the value used by AlphaRuns, which
// *accumulates* SCALE pixels worth of "alpha" in [0,(256/SCALE)]
// to produce a final value in [0, 255].
fn coverage_to_partial_alpha(mut aa: u32) -> AlphaU8 {
    aa <<= 8 - 2 * SHIFT;
    aa as AlphaU8
}
