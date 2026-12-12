// Copyright 2026 Ulrik Sverdrup "bluss"
//
// Licensed under the Apache License, Version 2.0 <LICENSE-APACHE or
// http://www.apache.org/licenses/LICENSE-2.0> or the MIT license
// <LICENSE-MIT or http://opensource.org/licenses/MIT>, at your
// option. This file may not be copied, modified, or distributed
// except according to those terms.

//! Direct (unpacked) matrix multiplication for narrow output shapes.
//!
//! The packed microkernel strategy is a poor fit when the output is a thin
//! slab: packing A costs a full read and write of A, the microkernel pads
//! every tile out to MR x NR (so a 3001 x 256 by 1 product runs a 8 x 4
//! kernel for an 8 x 1 result), and the packing buffers dominate the working
//! set. For those shapes we multiply directly, in the loop order that makes
//! the inner loop contiguous:
//!
//! - dot: both operands contiguous along `k`; independent dot products.
//! - dot-pair: A rows contiguous along `k`, a row-major B with a handful of
//!   columns; one pass over B per A row produces the whole output row.
//! - row: B and C contiguous along `n`; per-row rank-one updates.
//! - col: A and C contiguous along `m`; per-column rank-one updates.
//!
//! Only the arithmetic lives here. The caller decides when this is
//! profitable, and all strides are honored: the "contiguous" checks are
//! exact equality, so negative strides and gaps go to the scalar paths.
//! When `beta` is zero, C is never read, so stale NaNs are overwritten.

use crate::kernel::Element;

/// Does this shape want the direct path?
///
/// The packed path wins for squarish outputs because of its cache blocking;
/// direct wins when the output is a thin slab (the microkernel then pads a
/// lot) or tiny (the pipeline's fixed costs dominate). We only take the
/// direct path when one of the vectorized loop orders below is available;
/// otherwise the packed path is still the better choice.
#[inline]
pub(crate) fn use_direct(
    m: usize, k: usize, n: usize,
    rsa: isize, csa: isize, rsb: isize, csb: isize,
    rsc: isize, csc: isize,
) -> bool {
    let _ = (rsb, rsc);
    let out = m.saturating_mul(n);
    // Tiny products are cheap either way and the packed pipeline has lower
    // fixed cost, so leave them to it.
    if out.saturating_mul(k) < 1 << 12 {
        return false;
    }
    // Thin output slabs only; squarish outputs are better served by the
    // packed path's cache blocking.
    let thin = (n <= 16 || m <= 16) && out <= 1 << 20;
    if !thin {
        return false;
    }
    // Only when one of the vectorized loop orders is available.
    (csa == 1 && rsb == 1)          // dot
        || (csa == 1 && m <= 4)     // dot-pair (row-major small B)
        || (csb == 1 && csc == 1)   // row
        || (rsa == 1 && rsc == 1)   // col
        || csb == 1                 // row, scalar C columns
}

/// Backend primitives, implemented for f32 and f64.
///
/// # Safety
///
/// The caller must have verified the target features the backend requires.
pub(crate) trait DirectOps<T>: 'static {
    /// Dot product of two contiguous runs of length `k`.
    unsafe fn dot(a: *const T, b: *const T, k: usize) -> T;
    /// Dot product of a contiguous run of length `k` against every column of
    /// a row-major `k x n` matrix with column stride `n`, for small `n`.
    /// Writes `out[0..n]`.
    unsafe fn dot_cols_small(a: *const T, b: *const T, k: usize, n: usize, out: *mut T);
    /// `c[..n] += alpha * b[..n]`, contiguous.
    unsafe fn axpy(c: *mut T, b: *const T, alpha: T, n: usize);
    /// `c[i] += a[i] * b` for `i in 0..m`, contiguous.
    unsafe fn axpy_col(c: *mut T, a: *const T, b: T, m: usize);
}

// ---------------------------------------------------------------- scalar

pub(crate) struct ScalarBackend;

unsafe fn dot_scalar<T: Element>(a: *const T, b: *const T, k: usize) -> T {
    let mut acc0 = T::zero();
    let mut acc1 = T::zero();
    let mut acc2 = T::zero();
    let mut acc3 = T::zero();
    let mut l = 0;
    while l + 4 <= k {
        acc0 = acc0.mul_add(*a.add(l), *b.add(l));
        acc1 = acc1.mul_add(*a.add(l + 1), *b.add(l + 1));
        acc2 = acc2.mul_add(*a.add(l + 2), *b.add(l + 2));
        acc3 = acc3.mul_add(*a.add(l + 3), *b.add(l + 3));
        l += 4;
    }
    while l < k {
        acc0 = acc0.mul_add(*a.add(l), *b.add(l));
        l += 1;
    }
    acc0.add(acc1).add(acc2.add(acc3))
}

unsafe fn dot_cols_small_scalar<T: Element>(a: *const T, b: *const T, k: usize, n: usize, out: *mut T) {
    // Up to 4 accumulators; `n` is small by contract.
    let mut acc = [T::zero(); 4];
    debug_assert!(n <= 4);
    let mut l = 0;
    while l < k {
        let av = *a.add(l);
        let bp = b.add(l * n);
        let mut j = 0;
        while j < n {
            acc[j] = acc[j].mul_add(av, *bp.add(j));
            j += 1;
        }
        l += 1;
    }
    let mut j = 0;
    while j < n {
        *out.add(j) = acc[j];
        j += 1;
    }
}

unsafe fn axpy_scalar<T: Element>(c: *mut T, b: *const T, alpha: T, n: usize) {
    let mut j = 0;
    while j < n {
        *c.add(j) = (*c.add(j)).mul_add(alpha, *b.add(j));
        j += 1;
    }
}

unsafe fn axpy_col_scalar<T: Element>(c: *mut T, a: *const T, b: T, m: usize) {
    let mut i = 0;
    while i < m {
        *c.add(i) = (*c.add(i)).mul_add(*a.add(i), b);
        i += 1;
    }
}

impl DirectOps<f32> for ScalarBackend {
    #[inline]
    unsafe fn dot(a: *const f32, b: *const f32, k: usize) -> f32 {
        dot_scalar(a, b, k)
    }
    #[inline]
    unsafe fn dot_cols_small(a: *const f32, b: *const f32, k: usize, n: usize, out: *mut f32) {
        dot_cols_small_scalar(a, b, k, n, out)
    }
    #[inline]
    unsafe fn axpy(c: *mut f32, b: *const f32, alpha: f32, n: usize) {
        axpy_scalar(c, b, alpha, n)
    }
    #[inline]
    unsafe fn axpy_col(c: *mut f32, a: *const f32, b: f32, m: usize) {
        axpy_col_scalar(c, a, b, m)
    }
}

impl DirectOps<f64> for ScalarBackend {
    #[inline]
    unsafe fn dot(a: *const f64, b: *const f64, k: usize) -> f64 {
        dot_scalar(a, b, k)
    }
    #[inline]
    unsafe fn dot_cols_small(a: *const f64, b: *const f64, k: usize, n: usize, out: *mut f64) {
        dot_cols_small_scalar(a, b, k, n, out)
    }
    #[inline]
    unsafe fn axpy(c: *mut f64, b: *const f64, alpha: f64, n: usize) {
        axpy_scalar(c, b, alpha, n)
    }
    #[inline]
    unsafe fn axpy_col(c: *mut f64, a: *const f64, b: f64, m: usize) {
        axpy_col_scalar(c, a, b, m)
    }
}

// ---------------------------------------------------------------- neon

#[cfg(target_arch = "aarch64")]
pub(crate) struct NeonBackend;

#[cfg(target_arch = "aarch64")]
mod neon {
    use core::arch::aarch64::*;

    #[target_feature(enable = "neon")]
    pub(super) unsafe fn dot_f64(a: *const f64, b: *const f64, k: usize) -> f64 {
        let mut a0 = vdupq_n_f64(0.);
        let mut a1 = vdupq_n_f64(0.);
        let mut a2 = vdupq_n_f64(0.);
        let mut a3 = vdupq_n_f64(0.);
        let mut l = 0;
        while l + 8 <= k {
            a0 = vfmaq_f64(a0, vld1q_f64(a.add(l)), vld1q_f64(b.add(l)));
            a1 = vfmaq_f64(a1, vld1q_f64(a.add(l + 2)), vld1q_f64(b.add(l + 2)));
            a2 = vfmaq_f64(a2, vld1q_f64(a.add(l + 4)), vld1q_f64(b.add(l + 4)));
            a3 = vfmaq_f64(a3, vld1q_f64(a.add(l + 6)), vld1q_f64(b.add(l + 6)));
            l += 8;
        }
        a0 = vaddq_f64(a0, a1);
        a2 = vaddq_f64(a2, a3);
        let mut s = vaddvq_f64(vaddq_f64(a0, a2));
        while l < k {
            s += *a.add(l) * *b.add(l);
            l += 1;
        }
        s
    }

    /// Dot product of `a[..k]` against every column of a row-major `k x n`
    /// matrix with `n <= 4`. Uses `n` independent accumulator vectors and
    /// handles the two- and three-column cases without a generic tail.
    #[target_feature(enable = "neon")]
    pub(super) unsafe fn dot_cols_small_f64(
        a: *const f64, b: *const f64, k: usize, n: usize, out: *mut f64,
    ) {
        match n {
            1 => {
                let mut s0 = vdupq_n_f64(0.);
                let mut s1 = vdupq_n_f64(0.);
                let mut l = 0;
                while l + 4 <= k {
                    s0 = vfmaq_f64(s0, vld1q_f64(a.add(l)), vld1q_f64(b.add(l)));
                    s1 = vfmaq_f64(s1, vld1q_f64(a.add(l + 2)), vld1q_f64(b.add(l + 2)));
                    l += 4;
                }
                let mut s = vaddvq_f64(vaddq_f64(s0, s1));
                while l < k { s += *a.add(l) * *b.add(l); l += 1; }
                *out = s;
            }
            2 => {
                let mut s0 = vdupq_n_f64(0.);
                let mut s1 = vdupq_n_f64(0.);
                let mut t0 = vdupq_n_f64(0.);
                let mut t1 = vdupq_n_f64(0.);
                let mut l = 0;
                while l + 4 <= k {
                    let av = vld1q_f64(a.add(l));
                    let av2 = vld1q_f64(a.add(l + 2));
                    let bv = vld2q_f64(b.add(2 * l));
                    let bv2 = vld2q_f64(b.add(2 * l + 4));
                    s0 = vfmaq_f64(s0, av, bv.0);
                    s1 = vfmaq_f64(s1, av, bv.1);
                    t0 = vfmaq_f64(t0, av2, bv2.0);
                    t1 = vfmaq_f64(t1, av2, bv2.1);
                    l += 4;
                }
                let mut r0 = vaddvq_f64(vaddq_f64(s0, t0));
                let mut r1 = vaddvq_f64(vaddq_f64(s1, t1));
                while l < k {
                    let av = *a.add(l);
                    r0 += av * *b.add(2 * l);
                    r1 += av * *b.add(2 * l + 1);
                    l += 1;
                }
                *out = r0;
                *out.add(1) = r1;
            }
            _ => {
                // 3 or 4 columns: scalar accumulation with independent terms.
                let mut acc = [0.0f64; 4];
                let mut l = 0;
                while l < k {
                    let av = *a.add(l);
                    let bp = b.add(l * n);
                    let mut j = 0;
                    while j < 3 {
                        
                        acc[j] = acc[j] + av * *bp.add(j);
                        j += 1;
                    }
                    if n == 4 {
                        acc[3] = acc[3] + av * *bp.add(3);
                    }
                    l += 1;
                }
                let mut j = 0;
                while j < n { *out.add(j) = acc[j]; j += 1; }
            }
        }
    }

    #[target_feature(enable = "neon")]
    pub(super) unsafe fn axpy_f64(c: *mut f64, b: *const f64, alpha: f64, n: usize) {
        let av = vdupq_n_f64(alpha);
        let mut j = 0;
        while j + 8 <= n {
            let c0 = vld1q_f64(c.add(j));
            let c1 = vld1q_f64(c.add(j + 2));
            let c2 = vld1q_f64(c.add(j + 4));
            let c3 = vld1q_f64(c.add(j + 6));
            vst1q_f64(c.add(j), vfmaq_f64(c0, av, vld1q_f64(b.add(j))));
            vst1q_f64(c.add(j + 2), vfmaq_f64(c1, av, vld1q_f64(b.add(j + 2))));
            vst1q_f64(c.add(j + 4), vfmaq_f64(c2, av, vld1q_f64(b.add(j + 4))));
            vst1q_f64(c.add(j + 6), vfmaq_f64(c3, av, vld1q_f64(b.add(j + 6))));
            j += 8;
        }
        while j < n {
            *c.add(j) += alpha * *b.add(j);
            j += 1;
        }
    }

    #[target_feature(enable = "neon")]
    pub(super) unsafe fn axpy_col_f64(c: *mut f64, a: *const f64, b: f64, m: usize) {
        let bv = vdupq_n_f64(b);
        let mut i = 0;
        while i + 8 <= m {
            let c0 = vld1q_f64(c.add(i));
            let c1 = vld1q_f64(c.add(i + 2));
            let c2 = vld1q_f64(c.add(i + 4));
            let c3 = vld1q_f64(c.add(i + 6));
            vst1q_f64(c.add(i), vfmaq_f64(c0, vld1q_f64(a.add(i)), bv));
            vst1q_f64(c.add(i + 2), vfmaq_f64(c1, vld1q_f64(a.add(i + 2)), bv));
            vst1q_f64(c.add(i + 4), vfmaq_f64(c2, vld1q_f64(a.add(i + 4)), bv));
            vst1q_f64(c.add(i + 6), vfmaq_f64(c3, vld1q_f64(a.add(i + 6)), bv));
            i += 8;
        }
        while i < m {
            *c.add(i) += *a.add(i) * b;
            i += 1;
        }
    }

    #[target_feature(enable = "neon")]
    pub(super) unsafe fn dot_f32(a: *const f32, b: *const f32, k: usize) -> f32 {
        let mut a0 = vdupq_n_f32(0.);
        let mut a1 = vdupq_n_f32(0.);
        let mut a2 = vdupq_n_f32(0.);
        let mut a3 = vdupq_n_f32(0.);
        let mut l = 0;
        while l + 16 <= k {
            a0 = vfmaq_f32(a0, vld1q_f32(a.add(l)), vld1q_f32(b.add(l)));
            a1 = vfmaq_f32(a1, vld1q_f32(a.add(l + 4)), vld1q_f32(b.add(l + 4)));
            a2 = vfmaq_f32(a2, vld1q_f32(a.add(l + 8)), vld1q_f32(b.add(l + 8)));
            a3 = vfmaq_f32(a3, vld1q_f32(a.add(l + 12)), vld1q_f32(b.add(l + 12)));
            l += 16;
        }
        a0 = vaddq_f32(a0, a1);
        a2 = vaddq_f32(a2, a3);
        let mut s = vaddvq_f32(vaddq_f32(a0, a2));
        while l < k {
            s += *a.add(l) * *b.add(l);
            l += 1;
        }
        s
    }

    #[target_feature(enable = "neon")]
    pub(super) unsafe fn dot_cols_small_f32(
        a: *const f32, b: *const f32, k: usize, n: usize, out: *mut f32,
    ) {
        match n {
            1 => {
                let mut s0 = vdupq_n_f32(0.);
                let mut s1 = vdupq_n_f32(0.);
                let mut l = 0;
                while l + 8 <= k {
                    s0 = vfmaq_f32(s0, vld1q_f32(a.add(l)), vld1q_f32(b.add(l)));
                    s1 = vfmaq_f32(s1, vld1q_f32(a.add(l + 4)), vld1q_f32(b.add(l + 4)));
                    l += 8;
                }
                let mut s = vaddvq_f32(vaddq_f32(s0, s1));
                while l < k { s += *a.add(l) * *b.add(l); l += 1; }
                *out = s;
            }
            2 => {
                let mut s0 = vdupq_n_f32(0.);
                let mut s1 = vdupq_n_f32(0.);
                let mut t0 = vdupq_n_f32(0.);
                let mut t1 = vdupq_n_f32(0.);
                let mut l = 0;
                while l + 8 <= k {
                    let av = vld1q_f32(a.add(l));
                    let av2 = vld1q_f32(a.add(l + 4));
                    let bv = vld2q_f32(b.add(2 * l));
                    let bv2 = vld2q_f32(b.add(2 * l + 8));
                    s0 = vfmaq_f32(s0, av, bv.0);
                    s1 = vfmaq_f32(s1, av, bv.1);
                    t0 = vfmaq_f32(t0, av2, bv2.0);
                    t1 = vfmaq_f32(t1, av2, bv2.1);
                    l += 8;
                }
                let mut r0 = vaddvq_f32(vaddq_f32(s0, t0));
                let mut r1 = vaddvq_f32(vaddq_f32(s1, t1));
                while l < k {
                    let av = *a.add(l);
                    r0 += av * *b.add(2 * l);
                    r1 += av * *b.add(2 * l + 1);
                    l += 1;
                }
                *out = r0;
                *out.add(1) = r1;
            }
            _ => {
                let mut acc = [0.0f32; 4];
                let mut l = 0;
                while l < k {
                    let av = *a.add(l);
                    let bp = b.add(l * n);
                    let mut j = 0;
                    while j < 3 {
                        
                        acc[j] = acc[j] + av * *bp.add(j);
                        j += 1;
                    }
                    if n == 4 {
                        acc[3] = acc[3] + av * *bp.add(3);
                    }
                    l += 1;
                }
                let mut j = 0;
                while j < n { *out.add(j) = acc[j]; j += 1; }
            }
        }
    }

    #[target_feature(enable = "neon")]
    pub(super) unsafe fn axpy_f32(c: *mut f32, b: *const f32, alpha: f32, n: usize) {
        let av = vdupq_n_f32(alpha);
        let mut j = 0;
        while j + 16 <= n {
            let c0 = vld1q_f32(c.add(j));
            let c1 = vld1q_f32(c.add(j + 4));
            let c2 = vld1q_f32(c.add(j + 8));
            let c3 = vld1q_f32(c.add(j + 12));
            vst1q_f32(c.add(j), vfmaq_f32(c0, av, vld1q_f32(b.add(j))));
            vst1q_f32(c.add(j + 4), vfmaq_f32(c1, av, vld1q_f32(b.add(j + 4))));
            vst1q_f32(c.add(j + 8), vfmaq_f32(c2, av, vld1q_f32(b.add(j + 8))));
            vst1q_f32(c.add(j + 12), vfmaq_f32(c3, av, vld1q_f32(b.add(j + 12))));
            j += 16;
        }
        while j < n {
            *c.add(j) += alpha * *b.add(j);
            j += 1;
        }
    }

    #[target_feature(enable = "neon")]
    pub(super) unsafe fn axpy_col_f32(c: *mut f32, a: *const f32, b: f32, m: usize) {
        let bv = vdupq_n_f32(b);
        let mut i = 0;
        while i + 16 <= m {
            let c0 = vld1q_f32(c.add(i));
            let c1 = vld1q_f32(c.add(i + 4));
            let c2 = vld1q_f32(c.add(i + 8));
            let c3 = vld1q_f32(c.add(i + 12));
            vst1q_f32(c.add(i), vfmaq_f32(c0, vld1q_f32(a.add(i)), bv));
            vst1q_f32(c.add(i + 4), vfmaq_f32(c1, vld1q_f32(a.add(i + 4)), bv));
            vst1q_f32(c.add(i + 8), vfmaq_f32(c2, vld1q_f32(a.add(i + 8)), bv));
            vst1q_f32(c.add(i + 12), vfmaq_f32(c3, vld1q_f32(a.add(i + 12)), bv));
            i += 16;
        }
        while i < m {
            *c.add(i) += *a.add(i) * b;
            i += 1;
        }
    }
}

#[cfg(target_arch = "aarch64")]
impl DirectOps<f64> for NeonBackend {
    #[inline]
    #[target_feature(enable = "neon")]
    unsafe fn dot(a: *const f64, b: *const f64, k: usize) -> f64 {
        neon::dot_f64(a, b, k)
    }
    #[inline]
    #[target_feature(enable = "neon")]
    unsafe fn dot_cols_small(a: *const f64, b: *const f64, k: usize, n: usize, out: *mut f64) {
        neon::dot_cols_small_f64(a, b, k, n, out)
    }
    #[inline]
    #[target_feature(enable = "neon")]
    unsafe fn axpy(c: *mut f64, b: *const f64, alpha: f64, n: usize) {
        neon::axpy_f64(c, b, alpha, n)
    }
    #[inline]
    #[target_feature(enable = "neon")]
    unsafe fn axpy_col(c: *mut f64, a: *const f64, b: f64, m: usize) {
        neon::axpy_col_f64(c, a, b, m)
    }
}

#[cfg(target_arch = "aarch64")]
impl DirectOps<f32> for NeonBackend {
    #[inline]
    #[target_feature(enable = "neon")]
    unsafe fn dot(a: *const f32, b: *const f32, k: usize) -> f32 {
        neon::dot_f32(a, b, k)
    }
    #[inline]
    #[target_feature(enable = "neon")]
    unsafe fn dot_cols_small(a: *const f32, b: *const f32, k: usize, n: usize, out: *mut f32) {
        neon::dot_cols_small_f32(a, b, k, n, out)
    }
    #[inline]
    #[target_feature(enable = "neon")]
    unsafe fn axpy(c: *mut f32, b: *const f32, alpha: f32, n: usize) {
        neon::axpy_f32(c, b, alpha, n)
    }
    #[inline]
    #[target_feature(enable = "neon")]
    unsafe fn axpy_col(c: *mut f32, a: *const f32, b: f32, m: usize) {
        neon::axpy_col_f32(c, a, b, m)
    }
}

// ---------------------------------------------------------------- sse2

#[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
pub(crate) struct Sse2Backend;

#[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
mod sse2 {
    #[cfg(target_arch = "x86")]
    use core::arch::x86::*;
    #[cfg(target_arch = "x86_64")]
    use core::arch::x86_64::*;

    #[target_feature(enable = "sse2")]
    pub(super) unsafe fn dot_f64(a: *const f64, b: *const f64, k: usize) -> f64 {
        let mut a0 = _mm_setzero_pd();
        let mut a1 = _mm_setzero_pd();
        let mut a2 = _mm_setzero_pd();
        let mut a3 = _mm_setzero_pd();
        let mut l = 0;
        while l + 8 <= k {
            a0 = _mm_add_pd(a0, _mm_mul_pd(_mm_loadu_pd(a.add(l)), _mm_loadu_pd(b.add(l))));
            a1 = _mm_add_pd(a1, _mm_mul_pd(_mm_loadu_pd(a.add(l + 2)), _mm_loadu_pd(b.add(l + 2))));
            a2 = _mm_add_pd(a2, _mm_mul_pd(_mm_loadu_pd(a.add(l + 4)), _mm_loadu_pd(b.add(l + 4))));
            a3 = _mm_add_pd(a3, _mm_mul_pd(_mm_loadu_pd(a.add(l + 6)), _mm_loadu_pd(b.add(l + 6))));
            l += 8;
        }
        a0 = _mm_add_pd(a0, a1);
        a2 = _mm_add_pd(a2, a3);
        a0 = _mm_add_pd(a0, a2);
        let mut tmp = [0.0f64; 2];
        _mm_storeu_pd(tmp.as_mut_ptr(), a0);
        let mut s = tmp[0] + tmp[1];
        while l < k {
            s += *a.add(l) * *b.add(l);
            l += 1;
        }
        s
    }

    #[target_feature(enable = "sse2")]
    pub(super) unsafe fn dot_f32(a: *const f32, b: *const f32, k: usize) -> f32 {
        let mut a0 = _mm_setzero_ps();
        let mut a1 = _mm_setzero_ps();
        let mut a2 = _mm_setzero_ps();
        let mut a3 = _mm_setzero_ps();
        let mut l = 0;
        while l + 16 <= k {
            a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(a.add(l)), _mm_loadu_ps(b.add(l))));
            a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_loadu_ps(a.add(l + 4)), _mm_loadu_ps(b.add(l + 4))));
            a2 = _mm_add_ps(a2, _mm_mul_ps(_mm_loadu_ps(a.add(l + 8)), _mm_loadu_ps(b.add(l + 8))));
            a3 = _mm_add_ps(a3, _mm_mul_ps(_mm_loadu_ps(a.add(l + 12)), _mm_loadu_ps(b.add(l + 12))));
            l += 16;
        }
        a0 = _mm_add_ps(a0, a1);
        a2 = _mm_add_ps(a2, a3);
        a0 = _mm_add_ps(a0, a2);
        let mut tmp = [0.0f32; 4];
        _mm_storeu_ps(tmp.as_mut_ptr(), a0);
        let mut s = (tmp[0] + tmp[1]) + (tmp[2] + tmp[3]);
        while l < k {
            s += *a.add(l) * *b.add(l);
            l += 1;
        }
        s
    }

    #[target_feature(enable = "sse2")]
    pub(super) unsafe fn axpy_f64(c: *mut f64, b: *const f64, alpha: f64, n: usize) {
        let av = _mm_set1_pd(alpha);
        let mut j = 0;
        while j + 4 <= n {
            _mm_storeu_pd(c.add(j), _mm_add_pd(_mm_loadu_pd(c.add(j)), _mm_mul_pd(av, _mm_loadu_pd(b.add(j)))));
            _mm_storeu_pd(c.add(j + 2), _mm_add_pd(_mm_loadu_pd(c.add(j + 2)), _mm_mul_pd(av, _mm_loadu_pd(b.add(j + 2)))));
            j += 4;
        }
        while j < n {
            *c.add(j) += alpha * *b.add(j);
            j += 1;
        }
    }

    #[target_feature(enable = "sse2")]
    pub(super) unsafe fn axpy_f32(c: *mut f32, b: *const f32, alpha: f32, n: usize) {
        let av = _mm_set1_ps(alpha);
        let mut j = 0;
        while j + 16 <= n {
            for q in 0..4 {
                let p = j + 4 * q;
                _mm_storeu_ps(c.add(p), _mm_add_ps(_mm_loadu_ps(c.add(p)), _mm_mul_ps(av, _mm_loadu_ps(b.add(p)))));
            }
            j += 16;
        }
        while j < n {
            *c.add(j) += alpha * *b.add(j);
            j += 1;
        }
    }

    #[target_feature(enable = "sse2")]
    pub(super) unsafe fn axpy_col_f64(c: *mut f64, a: *const f64, b: f64, m: usize) {
        let bv = _mm_set1_pd(b);
        let mut i = 0;
        while i + 4 <= m {
            _mm_storeu_pd(c.add(i), _mm_add_pd(_mm_loadu_pd(c.add(i)), _mm_mul_pd(_mm_loadu_pd(a.add(i)), bv)));
            _mm_storeu_pd(c.add(i + 2), _mm_add_pd(_mm_loadu_pd(c.add(i + 2)), _mm_mul_pd(_mm_loadu_pd(a.add(i + 2)), bv)));
            i += 4;
        }
        while i < m {
            *c.add(i) += *a.add(i) * b;
            i += 1;
        }
    }

    #[target_feature(enable = "sse2")]
    pub(super) unsafe fn axpy_col_f32(c: *mut f32, a: *const f32, b: f32, m: usize) {
        let bv = _mm_set1_ps(b);
        let mut i = 0;
        while i + 16 <= m {
            for q in 0..4 {
                let p = i + 4 * q;
                _mm_storeu_ps(c.add(p), _mm_add_ps(_mm_loadu_ps(c.add(p)), _mm_mul_ps(_mm_loadu_ps(a.add(p)), bv)));
            }
            i += 16;
        }
        while i < m {
            *c.add(i) += *a.add(i) * b;
            i += 1;
        }
    }
}

#[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
impl DirectOps<f64> for Sse2Backend {
    #[inline]
    #[target_feature(enable = "sse2")]
    unsafe fn dot(a: *const f64, b: *const f64, k: usize) -> f64 {
        sse2::dot_f64(a, b, k)
    }
    #[inline]
    unsafe fn dot_cols_small(a: *const f64, b: *const f64, k: usize, n: usize, out: *mut f64) {
        dot_cols_small_scalar(a, b, k, n, out)
    }
    #[inline]
    #[target_feature(enable = "sse2")]
    unsafe fn axpy(c: *mut f64, b: *const f64, alpha: f64, n: usize) {
        sse2::axpy_f64(c, b, alpha, n)
    }
    #[inline]
    #[target_feature(enable = "sse2")]
    unsafe fn axpy_col(c: *mut f64, a: *const f64, b: f64, m: usize) {
        sse2::axpy_col_f64(c, a, b, m)
    }
}

#[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
impl DirectOps<f32> for Sse2Backend {
    #[inline]
    #[target_feature(enable = "sse2")]
    unsafe fn dot(a: *const f32, b: *const f32, k: usize) -> f32 {
        sse2::dot_f32(a, b, k)
    }
    #[inline]
    unsafe fn dot_cols_small(a: *const f32, b: *const f32, k: usize, n: usize, out: *mut f32) {
        dot_cols_small_scalar(a, b, k, n, out)
    }
    #[inline]
    #[target_feature(enable = "sse2")]
    unsafe fn axpy(c: *mut f32, b: *const f32, alpha: f32, n: usize) {
        sse2::axpy_f32(c, b, alpha, n)
    }
    #[inline]
    #[target_feature(enable = "sse2")]
    unsafe fn axpy_col(c: *mut f32, a: *const f32, b: f32, m: usize) {
        sse2::axpy_col_f32(c, a, b, m)
    }
}

// ---------------------------------------------------------------- kernel selection

macro_rules! direct_entry {
    ($name:ident, $t:ty) => {
        /// Direct gemm for one element type; dispatches to the best
        /// available vector backend.
        ///
        /// # Safety
        ///
        /// Same contract as the public `sgemm`/`dgemm`.
        pub(crate) unsafe fn $name(
            m: usize, k: usize, n: usize,
            alpha: $t,
            a: *const $t, rsa: isize, csa: isize,
            b: *const $t, rsb: isize, csb: isize,
            beta: $t,
            c: *mut $t, rsc: isize, csc: isize,
        ) {
            #[cfg(target_arch = "aarch64")]
            {
                if is_aarch64_feature_detected_!("neon") {
                    return run::<$t, NeonBackend>(
                        m, k, n, alpha, a, rsa, csa, b, rsb, csb, beta, c, rsc, csc);
                }
            }
            #[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
            {
                // SSE2 is baseline on x86_64; on x86 it is detected.
                let has = cfg!(target_arch = "x86_64") || is_x86_feature_detected_!("sse2");
                if has {
                    return run::<$t, Sse2Backend>(
                        m, k, n, alpha, a, rsa, csa, b, rsb, csb, beta, c, rsc, csc);
                }
            }
            run::<$t, ScalarBackend>(
                m, k, n, alpha, a, rsa, csa, b, rsb, csb, beta, c, rsc, csc)
        }
    };
}

direct_entry!(sgemm_direct, f32);
direct_entry!(dgemm_direct, f64);

unsafe fn run<T: Element, B: DirectOps<T>>(
    m: usize, k: usize, n: usize,
    alpha: T,
    a: *const T, rsa: isize, csa: isize,
    b: *const T, rsb: isize, csb: isize,
    beta: T,
    c: *mut T, rsc: isize, csc: isize,
) {
    debug_assert!(m > 0 && k > 0 && n > 0);
    debug_assert!(m <= 1 || rsc != 0);
    debug_assert!(n <= 1 || csc != 0);

    let a_k = csa == 1;
    let b_k = rsb == 1;
    let b_n = csb == 1;

    // Both operands contiguous along k: independent dot products. The outer
    // loop runs over the larger dimension so the larger input streams once.
    if a_k && b_k {
        return dot_kernel::<T, B>(m, k, n, alpha, a, rsa, b, csb, beta, c, rsc, csc);
    }
    // A rows contiguous along k, row-major B with a handful of columns and
    // contiguous C rows: every output element of a row comes from one pass
    // over the A row and the streamed B.
    if a_k && b_n && n <= 4 && m > 4 && csc == 1 && rsb == n as isize {
        return dot_pair_rows::<T, B>(m, k, n, alpha, a, rsa, b, beta, c, rsc);
    }
    // B rows contiguous in n and C rows contiguous in n: per-row updates.
    if b_n && csc == 1 {
        return row_kernel::<T, B>(m, k, n, alpha, a, rsa, csa, b, rsb, beta, c, rsc);
    }
    // A and C columns contiguous in m: per-column updates. Checked before the
    // scalar C fallback because it vectorizes the actual reduction.
    if rsa == 1 && rsc == 1 {
        return col_kernel::<T, B>(m, k, n, alpha, a, csa, b, rsb, csb, beta, c, csc);
    }
    // B rows contiguous in n but C columns strided: scalar C updates.
    if b_n {
        return row_kernel_scalar::<T>(m, k, n, alpha, a, rsa, csa, b, rsb, beta, c, rsc, csc);
    }
    generic_kernel::<T>(m, k, n, alpha, a, rsa, csa, b, rsb, csb, beta, c, rsc, csc);
}


/// Both operands contiguous along `k`: independent dot products. The outer
/// loop runs over the larger dimension so the larger input is streamed once.
unsafe fn dot_kernel<T: Element, B: DirectOps<T>>(
    m: usize, k: usize, n: usize,
    alpha: T,
    a: *const T, rsa: isize,
    b: *const T, csb: isize,
    beta: T,
    c: *mut T, rsc: isize, csc: isize,
) {
    if m >= n {
        let mut i = 0;
        while i < m {
            let arow = a.offset(i as isize * rsa);
            let mut j = 0;
            while j < n {
                let ab = B::dot(arow, b.offset(j as isize * csb), k);
                store_out::<T>(beta, alpha.mul(ab), c.offset(i as isize * rsc + j as isize * csc));
                j += 1;
            }
            i += 1;
        }
    } else {
        let mut j = 0;
        while j < n {
            let bcol = b.offset(j as isize * csb);
            let mut i = 0;
            while i < m {
                let ab = B::dot(a.offset(i as isize * rsa), bcol, k);
                store_out::<T>(beta, alpha.mul(ab), c.offset(i as isize * rsc + j as isize * csc));
                i += 1;
            }
            j += 1;
        }
    }
}


/// Each A row is contiguous along `k`, B is a row-major `k x n` matrix with
/// `n <= 4`, and C rows are contiguous: every output element of a row comes
/// from one pass over that A row, sharing the streamed B.
unsafe fn dot_pair_rows<T: Element, B: DirectOps<T>>(
    m: usize, k: usize, n: usize,
    alpha: T,
    a: *const T, rsa: isize,
    b: *const T,
    beta: T,
    c: *mut T, rsc: isize,
) {
    let mut res = [T::zero(); 4];
    let mut i = 0;
    while i < m {
        let arow = a.offset(i as isize * rsa);
        B::dot_cols_small(arow, b, k, n, res.as_mut_ptr());
        let crow = c.offset(i as isize * rsc);
        let mut j = 0;
        while j < n {
            store_out::<T>(beta, alpha.mul(res[j]), crow.add(j));
            j += 1;
        }
        i += 1;
    }
}

/// B and C rows contiguous in `n`; A may have any strides.
///
/// The `n` range is tiled so a tile of one C row stays in L1 while B streams
/// through it; each C element is then written back once.
unsafe fn row_kernel<T: Element, B: DirectOps<T>>(
    m: usize, k: usize, n: usize,
    alpha: T,
    a: *const T, rsa: isize, csa: isize,
    b: *const T, rsb: isize,
    beta: T,
    c: *mut T, rsc: isize,
) {
    let elem = core::mem::size_of::<T>().max(1);
    let tile = (8192 / elem).max(16).min(n);

    let mut i = 0;
    while i < m {
        let arow = a.offset(i as isize * rsa);
        let crow = c.offset(i as isize * rsc);
        let mut j0 = 0;
        while j0 < n {
            let nt = (n - j0).min(tile);
            let ctile = crow.add(j0);
            scale_or_zero::<T>(ctile, beta, nt);
            let mut ap = arow;
            let mut brow = b.offset(j0 as isize);
            let mut l = 0;
            while l < k {
                let av = alpha.mul(*ap);
                B::axpy(ctile, brow, av, nt);
                ap = ap.offset(csa);
                brow = brow.offset(rsb);
                l += 1;
            }
            j0 += nt;
        }
        i += 1;
    }
}

/// A and C columns contiguous in `m`; B may have any strides.
///
/// The `m` range is tiled so a tile of each C column stays in L1.
unsafe fn col_kernel<T: Element, B: DirectOps<T>>(
    m: usize, k: usize, n: usize,
    alpha: T,
    a: *const T, csa: isize,
    b: *const T, rsb: isize, csb: isize,
    beta: T,
    c: *mut T, csc: isize,
) {
    let elem = core::mem::size_of::<T>().max(1);
    // Tile the rows so the C tile stays in L1. Larger tiles need a bigger
    // working set per k step: C tile (mt*n), A column strip (mt) and B row
    // (n). 32 KiB is a good compromise and matches the measured optimum.
    let tile = (32768 / (elem * (n.max(1) + 1))).max(256).min(m);

    let mut i0 = 0;
    while i0 < m {
        let mt = (m - i0).min(tile);
        let mut j = 0;
        while j < n {
            scale_or_zero::<T>(c.offset(i0 as isize + j as isize * csc), beta, mt);
            j += 1;
        }
        let mut l = 0;
        while l < k {
            let acol = a.offset(i0 as isize + l as isize * csa);
            let mut j = 0;
            let mut bp = b.offset(l as isize * rsb);
            while j < n {
                let bv = alpha.mul(*bp);
                B::axpy_col(c.offset(i0 as isize + j as isize * csc), acol, bv, mt);
                bp = bp.offset(csb);
                j += 1;
            }
            l += 1;
        }
        i0 += mt;
    }
}

/// B rows contiguous in `n`, but C columns strided: scalar C updates.
unsafe fn row_kernel_scalar<T: Element>(
    m: usize, k: usize, n: usize,
    alpha: T,
    a: *const T, rsa: isize, csa: isize,
    b: *const T, rsb: isize,
    beta: T,
    c: *mut T, rsc: isize, csc: isize,
) {
    let mut i = 0;
    while i < m {
        let arow = a.offset(i as isize * rsa);
        let crow = c.offset(i as isize * rsc);
        let mut j = 0;
        while j < n {
            store_out::<T>(beta, T::zero(), crow.offset(j as isize * csc));
            j += 1;
        }
        let mut ap = arow;
        let mut brow = b;
        let mut l = 0;
        while l < k {
            let av = alpha.mul(*ap);
            let mut j = 0;
            while j < n {
                let cptr = crow.offset(j as isize * csc);
                *cptr = (*cptr).mul_add(av, *brow.add(j));
                j += 1;
            }
            ap = ap.offset(csa);
            brow = brow.offset(rsb);
            l += 1;
        }
        i += 1;
    }
}


/// Tiny fully generic triple loop.
unsafe fn generic_kernel<T: Element>(
    m: usize, k: usize, n: usize,
    alpha: T,
    a: *const T, rsa: isize, csa: isize,
    b: *const T, rsb: isize, csb: isize,
    beta: T,
    c: *mut T, rsc: isize, csc: isize,
) {
    let mut i = 0;
    while i < m {
        let mut j = 0;
        while j < n {
            let mut acc = T::zero();
            let mut l = 0;
            while l < k {
                acc = acc.mul_add(
                    *a.offset(i as isize * rsa + l as isize * csa),
                    *b.offset(l as isize * rsb + j as isize * csb),
                );
                l += 1;
            }
            store_out::<T>(beta, alpha.mul(acc), c.offset(i as isize * rsc + j as isize * csc));
            j += 1;
        }
        i += 1;
    }
}

/// `dst[..n] ← beta * dst[..n]`, or zero when beta is zero (never reading).
#[inline]
unsafe fn scale_or_zero<T: Element>(dst: *mut T, beta: T, n: usize) {
    let mut i = 0;
    if beta.is_zero() {
        while i < n {
            *dst.add(i) = T::zero();
            i += 1;
        }
    } else {
        while i < n {
            *dst.add(i) = beta.mul(*dst.add(i));
            i += 1;
        }
    }
}

/// Compute `α·AB + β·C` for a single element and store it. C is never read
/// when `beta` is zero.
#[inline(always)]
unsafe fn store_out<T: Element>(beta: T, ab: T, cptr: *mut T) {
    if beta.is_zero() {
        *cptr = ab;
    } else {
        *cptr = beta.mul(*cptr).add(ab);
    }
}
