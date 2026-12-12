// Copyright 2026 Ulrik Sverdrup "bluss"
//
// Licensed under the Apache License, Version 2.0 <LICENSE-APACHE or
// http://www.apache.org/licenses/LICENSE-2.0> or the MIT license
// <LICENSE-MIT or http://opensource.org/licenses/MIT>, at your
// option. This file may not be copied, modified, or distributed
// except according to those terms.

//! Per-thread reusable scratch memory for the packing buffers.
//!
//! The packing buffers are temporary, so they can be cached between gemm
//! calls. That removes the per-call heap allocation (and the page faults
//! that come with touching fresh memory).

use core::mem::size_of;
use core::ptr;

#[cfg(not(feature = "std"))]
use crate::aligned_alloc::Alloc;

/// A block of scratch memory of the requested size and alignment.
///
/// The memory is only valid until the guard is dropped. Dropping returns the
/// memory to the per-thread cache instead of freeing it.
pub(crate) struct ScratchBuf<T> {
    ptr: *mut T,
    #[cfg(feature = "std")]
    cache: *mut Cache,
    #[cfg(not(feature = "std"))]
    owned: Alloc<T>,
}

impl<T> ScratchBuf<T> {
    #[inline]
    pub(crate) fn ptr_mut(&mut self) -> *mut T {
        self.ptr
    }
}

#[cfg(feature = "std")]
impl<T> Drop for ScratchBuf<T> {
    fn drop(&mut self) {
        unsafe {
            (*self.cache).busy = false;
        }
    }
}

/// Allocate (or reuse) a scratch buffer of `nelem` elements with the given
/// alignment.
///
/// # Safety
///
/// The returned buffer must not be used after the guard is dropped. Scratch
/// buffers from the same thread may not be held simultaneously; that is
/// checked with a debug assertion.
#[cfg(feature = "std")]
pub(crate) unsafe fn scratch_buf<T>(nelem: usize, align: usize) -> ScratchBuf<T> {
    let align = align.max(core::mem::align_of::<T>());
    let bytes = nelem
        .checked_mul(size_of::<T>())
        .expect("matrix size overflow");
    let mut handle = ScratchBuf {
        ptr: ptr::null_mut(),
        cache: ptr::null_mut(),
    };
    SCRATCH.with(|cache| {
        let cache = cache.get();
        debug_assert!(!(*cache).busy, "nested use of the gemm scratch buffer");
        (*cache).busy = true;
        let ptr = (*cache).reserve(bytes, align) as *mut T;
        handle.ptr = ptr;
        handle.cache = cache;
    });
    handle
}

#[cfg(feature = "std")]
use std::alloc::{self, handle_alloc_error, Layout};
#[cfg(feature = "std")]
use std::cell::UnsafeCell;

#[cfg(feature = "std")]
thread_local! {
    static SCRATCH: UnsafeCell<Cache> = UnsafeCell::new(Cache::new());
}

#[cfg(feature = "std")]
struct Cache {
    ptr: *mut u8,
    cap: usize,
    align: usize,
    busy: bool,
}

#[cfg(feature = "std")]
impl Cache {
    const fn new() -> Self {
        Cache {
            ptr: ptr::null_mut(),
            cap: 0,
            align: 0,
            busy: false,
        }
    }

    /// Return memory of at least `bytes` bytes, aligned to `align`.
    unsafe fn reserve(&mut self, bytes: usize, align: usize) -> *mut u8 {
        // `align` is a power of two and at least align_of::<u8>().
        if bytes <= self.cap && align <= self.align {
            return self.ptr;
        }
        // Grow both capacity and alignment as needed; the cache is never
        // shrunk, so later calls of the same size do not allocate.
        let new_bytes = bytes.max(self.cap);
        let new_align = align.max(self.align);
        let layout = Layout::from_size_align(new_bytes, new_align).expect("bad layout");
        let ptr = alloc::alloc(layout);
        if ptr.is_null() {
            handle_alloc_error(layout);
        }
        if !self.ptr.is_null() {
            let old_layout =
                Layout::from_size_align_unchecked(self.cap, self.align);
            alloc::dealloc(self.ptr, old_layout);
        }
        self.ptr = ptr;
        self.cap = new_bytes;
        self.align = new_align;
        ptr
    }
}

#[cfg(feature = "std")]
impl Drop for Cache {
    fn drop(&mut self) {
        if !self.ptr.is_null() {
            unsafe {
                let layout =
                    Layout::from_size_align_unchecked(self.cap, self.align);
                alloc::dealloc(self.ptr, layout);
            }
        }
    }
}

/// no_std fallback: allocate per call.
#[cfg(not(feature = "std"))]
pub(crate) unsafe fn scratch_buf<T>(nelem: usize, align: usize) -> ScratchBuf<T> {
    let mut owned = Alloc::new(nelem, align);
    let ptr = owned.ptr_mut();
    ScratchBuf { ptr, owned }
}
