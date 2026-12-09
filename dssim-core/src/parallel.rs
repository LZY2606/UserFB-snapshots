//! Size-adaptive parallelism.
//!
//! The DSSIM pipeline is full of rayon fan-outs (per-scale `join`,
//! per-channel and per-pixel iterators, `par_bridge` over scales). For large
//! images that's the right call, but for the tiny sprites this library is
//! often fed (tens of pixels across), every work unit is smaller than the
//! cost of scheduling it, so a batch of small images spends most of its time
//! on task dispatch, synchronization and thread wake-ups — and on a busy
//! machine the oversubscription makes it even worse.
//!
//! Everything below this pixel count runs on the calling thread; larger
//! images keep the exact rayon code paths they always had.

/// Images with at least this many pixels are considered worth parallel work.
/// 16 384 px is well above the 16–47 px sprite range and well below any
/// photographic input, so the switch is unambiguous in practice.
pub(crate) const PARALLEL_MIN_PIXELS: usize = 1 << 14;

#[inline]
pub(crate) fn use_parallel(width: usize, height: usize) -> bool {
    cfg!(feature = "threads") && width * height >= PARALLEL_MIN_PIXELS
}

#[cfg(feature = "threads")]
#[inline]
pub(crate) fn join_maybe<A, B>(
    parallel: bool,
    a: impl FnOnce() -> A + Send,
    b: impl FnOnce() -> B + Send,
) -> (A, B)
where
    A: Send,
    B: Send,
{
    if parallel {
        rayon::join(a, b)
    } else {
        (a(), b())
    }
}

#[cfg(not(feature = "threads"))]
#[inline]
pub(crate) fn join_maybe<A, B>(_parallel: bool, a: impl FnOnce() -> A, b: impl FnOnce() -> B) -> (A, B) {
    (a(), b())
}

/// Map `0..len` indices through `f`, in parallel only when `parallel` is set.
/// The scalar branch is the same ordinary iterator the `threads`-disabled
/// build already uses, so non-threaded builds are unchanged.
#[cfg(feature = "threads")]
#[inline]
pub(crate) fn map_indexed<T, F>(parallel: bool, len: usize, f: F) -> Vec<T>
where
    T: Send,
    F: Fn(usize) -> T + Sync + Send,
{
    use rayon::prelude::*;
    if parallel {
        (0..len).into_par_iter().with_min_len(1 << 10).map(f).collect()
    } else {
        (0..len).map(f).collect()
    }
}

#[cfg(not(feature = "threads"))]
#[inline]
pub(crate) fn map_indexed<T, F>(_parallel: bool, len: usize, f: F) -> Vec<T>
where
    F: Fn(usize) -> T,
{
    (0..len).map(f).collect()
}

/// Like [`map_indexed`] but without a minimum chunk size. Used for the
/// 1–3 channel split, where every element must remain independently
/// schedulable (the original code used a bare `into_par_iter()` here).
#[cfg(feature = "threads")]
#[inline]
pub(crate) fn map_indexed_fine<T, F>(parallel: bool, len: usize, f: F) -> Vec<T>
where
    T: Send,
    F: Fn(usize) -> T + Sync + Send,
{
    use rayon::prelude::*;
    if parallel {
        (0..len).into_par_iter().map(f).collect()
    } else {
        (0..len).map(f).collect()
    }
}

#[cfg(not(feature = "threads"))]
#[inline]
pub(crate) fn map_indexed_fine<T, F>(_parallel: bool, len: usize, f: F) -> Vec<T>
where
    F: Fn(usize) -> T,
{
    (0..len).map(f).collect()
}

/// Owned variant of [`map_indexed`]: each input element is moved into `f`,
/// matching the previous `into_par_iter()` flow without extra clones. The
/// `with_max_len(1)` keeps the original per-channel split behavior (there
/// are only 1–3 channels).
#[cfg(feature = "threads")]
#[inline]
pub(crate) fn map_owned<T, U, F>(parallel: bool, input: Vec<T>, f: F) -> Vec<U>
where
    T: Send,
    U: Send,
    F: Fn(usize, T) -> U + Sync + Send,
{
    use rayon::prelude::*;
    if parallel {
        input.into_par_iter().with_max_len(1).enumerate().map(|(n, x)| f(n, x)).collect()
    } else {
        input.into_iter().enumerate().map(|(n, x)| f(n, x)).collect()
    }
}

#[cfg(not(feature = "threads"))]
#[inline]
pub(crate) fn map_owned<T, U, F>(_parallel: bool, input: Vec<T>, f: F) -> Vec<U>
where
    F: Fn(usize, T) -> U,
{
    input.into_iter().enumerate().map(|(n, x)| f(n, x)).collect()
}
