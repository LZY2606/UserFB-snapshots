// Copyright 2006 The Android Open Source Project
// Copyright 2020 Yevhenii Reizner
//
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

use crate::geom::ScreenIntRect;

use crate::alpha_runs::AlphaRun;
use crate::color::AlphaU8;
use crate::LengthU32;

/// Mask is used to describe alpha bitmaps.
pub struct Mask {
    pub image: [u8; 2],
    pub bounds: ScreenIntRect,
    pub row_bytes: u32,
}

/// Blitter is responsible for actually writing pixels into memory.
///
/// Besides efficiency, they handle clipping and antialiasing.
/// An object that implements Blitter contains all the context needed to generate pixels
/// for the destination and how src/generated pixels map to the destination.
/// The coordinates passed to the `blit_*` calls are in destination pixel space.
pub trait Blitter {
    /// Blits a horizontal run of one or more pixels.
    fn blit_h(&mut self, _x: u32, _y: u32, _width: LengthU32) {
        unreachable!()
    }

    /// Blits a horizontal run of antialiased pixels.
    ///
    /// runs[] is a *sparse* zero-terminated run-length encoding of spans of constant alpha values.
    ///
    /// The runs[] and antialias[] work together to represent long runs of pixels with the same
    /// alphas. The runs[] contains the number of pixels with the same alpha, and antialias[]
    /// contain the coverage value for that number of pixels. The runs[] (and antialias[]) are
    /// encoded in a clever way. The runs array is zero terminated, and has enough entries for
    /// each pixel plus one, in most cases some of the entries will not contain valid data. An entry
    /// in the runs array contains the number of pixels (np) that have the same alpha value. The
    /// next np value is found np entries away. For example, if runs[0] = 7, then the next valid
    /// entry will by at runs[7]. The runs array and antialias[] are coupled by index. So, if the
    /// np entry is at runs[45] = 12 then the alpha value can be found at antialias[45] = 0x88.
    /// This would mean to use an alpha value of 0x88 for the next 12 pixels starting at pixel 45.
    fn blit_anti_h(
        &mut self,
        _x: u32,
        _y: u32,
        _antialias: &mut [AlphaU8],
        _runs: &mut [AlphaRun],
    ) {
        unreachable!()
    }

    /// Blits a vertical run of pixels with a constant alpha value.
    fn blit_v(&mut self, _x: u32, _y: u32, _height: LengthU32, _alpha: AlphaU8) {
        unreachable!()
    }

    fn blit_anti_h2(&mut self, _x: u32, _y: u32, _alpha0: AlphaU8, _alpha1: AlphaU8) {
        unreachable!()
    }

    fn blit_anti_v2(&mut self, _x: u32, _y: u32, _alpha0: AlphaU8, _alpha1: AlphaU8) {
        unreachable!()
    }

    /// Blits a solid rectangle one or more pixels wide.
    fn blit_rect(&mut self, _rect: &ScreenIntRect) {
        unreachable!()
    }

    /// Blits a pattern of pixels defined by a rectangle-clipped mask.
    fn blit_mask(&mut self, _mask: &Mask, _clip: &ScreenIntRect) {
        unreachable!()
    }

    /// Blits a single scanline of per-pixel coverage values.
    ///
    /// `coverage[i]` is the AA coverage of pixel column `x + i`. Zero entries
    /// must be left untouched. The default implementation re-encodes the row as
    /// sparse runs and calls [`Blitter::blit_anti_h`]; specialized blitters may
    /// blend the coverage directly without any run-length encoding.
    fn blit_coverage_h(&mut self, x: u32, y: u32, coverage: &[AlphaU8]) {
        // Re-encode the dense coverage row into the sparse run-length format,
        // merging adjacent columns that share the same alpha. `coverage` itself
        // serves as the alpha array, since the blitter only reads the alpha at
        // each run's start position.
        let mut runs: alloc::vec::Vec<AlphaRun> = alloc::vec![None; coverage.len() + 1];
        let mut i = 0usize;
        let mut run_offset = 0usize;
        while i < coverage.len() {
            let alpha = coverage[i];
            let start = i;
            i += 1;
            while i < coverage.len() && coverage[i] == alpha {
                i += 1;
            }
            let len = (i - start) as u16;
            runs[run_offset] = core::num::NonZeroU16::new(len);
            run_offset += len as usize;
        }
        runs[run_offset] = None;

        self.blit_anti_h(x, y, &mut coverage.to_vec(), &mut runs);
    }

    /// Whether this blitter can blend a dense per-pixel coverage row itself
    /// (via [`Blitter::blit_coverage_h`]) cheaply and exactly. When `false`,
    /// the scan converter keeps using the run-length encoded supersampling
    /// blitter and calls [`Blitter::blit_anti_h`].
    fn use_dense_coverage(&self) -> bool {
        false
    }
}
