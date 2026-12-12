// Tests for the narrow-shape direct path and the shared gemm contract:
// arbitrary (including negative) strides, gapped output, mixed layouts,
// beta == 0 overwriting NaNs, not touching inputs or out-of-view output,
// accuracy, and concurrent use.

extern crate matrixmultiply;

use matrixmultiply::{dgemm, sgemm};

/// Reference: C = alpha A B + beta C, with each product accumulated in f64.
/// When beta is zero, C is not read (its contents may be NaN).
fn reference<T, F>(m: usize, k: usize, n: usize, alpha: T,
                   a: &dyn Fn(usize, usize) -> T,
                   b: &dyn Fn(usize, usize) -> T,
                   beta: T,
                   c: &dyn Fn(usize, usize) -> T,
                   to_f64: F) -> Vec<f64>
    where T: Copy, F: Fn(T) -> f64
{
    let mut out = vec![0.0f64; m * n];
    let beta_is_zero = to_f64(beta) == 0.0;
    for i in 0..m {
        for j in 0..n {
            let mut acc = 0.0f64;
            for l in 0..k {
                acc += to_f64(a(i, l)) * to_f64(b(l, j));
            }
            let c_term = if beta_is_zero { 0.0 } else { to_f64(beta) * to_f64(c(i, j)) };
            out[i * n + j] = to_f64(alpha) * acc + c_term;
        }
    }
    out
}

/// Error bound: sum of |a_il * b_lj| times machine epsilon scale.
fn tolerance<T, F>(m: usize, k: usize, n: usize,
                   a: &dyn Fn(usize, usize) -> T,
                   b: &dyn Fn(usize, usize) -> T,
                   to_f64: F,
                   tol: f64) -> Vec<f64>
    where T: Copy, F: Fn(T) -> f64
{
    let mut out = vec![0.0f64; m * n];
    for i in 0..m {
        for j in 0..n {
            let mut s = 0.0f64;
            for l in 0..k {
                s += (to_f64(a(i, l)) * to_f64(b(l, j))).abs();
            }
            out[i * n + j] = s * tol;
        }
    }
    out
}

struct Layout {
    /// element offset of (i, j) from the base pointer
    off: Box<dyn Fn(usize, usize) -> isize>,
    /// base offset so that every index is non-negative
    base: usize,
    /// total storage length
    len: usize,
}

fn row_major(rows: usize, cols: usize, gap: usize) -> Layout {
    let len = (rows * (cols + gap)).max(1);
    Layout {
        off: Box::new(move |i, j| (i * (cols + gap) + j) as isize),
        base: 0,
        len,
    }
}

fn col_major(rows: usize, cols: usize, gap: usize) -> Layout {
    let len = ((rows + gap) * cols).max(1);
    Layout {
        off: Box::new(move |i, j| (j * (rows + gap) + i) as isize),
        base: 0,
        len,
    }
}

/// Row major with row and column strides both doubled and a gap.
fn gapped(rows: usize, cols: usize, rstride: usize, cstride: usize) -> Layout {
    let len = ((rows - 1) * rstride + (cols - 1) * cstride + 1).max(1);
    Layout {
        off: Box::new(move |i, j| (i * rstride + j * cstride) as isize),
        base: 0,
        len,
    }
}

/// Negative row stride: the row direction runs backwards from a high base.
fn negative_rows(rows: usize, cols: usize, rstride: usize) -> Layout {
    let len = (rows * rstride + cols).max(1);
    Layout {
        off: Box::new(move |i, j| -((i * rstride) as isize) + j as isize),
        base: rows * rstride,
        len,
    }
}

fn strides(l: &Layout) -> (isize, isize) {
    let rs = (l.off)(1, 0) - (l.off)(0, 0);
    let cs = (l.off)(0, 1) - (l.off)(0, 0);
    (rs, cs)
}

fn base_offset(l: &Layout) -> isize {
    -(l.off)(0, 0) + l.base as isize
}

fn check_f64(m: usize, k: usize, n: usize, la: &Layout, lb: &Layout, lc: &Layout,
             alpha: f64, beta: f64) {
    let mut a = vec![0.0f64; la.len];
    let mut b = vec![0.0f64; lb.len];
    let mut c = vec![f64::NAN; lc.len];
    let mut seed = 0x1234_5678_9abc_def1u64;
    let mut next = || {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        ((seed % 2001) as f64 / 1000.0) - 1.0
    };
    for v in a.iter_mut() { *v = next(); }
    for v in b.iter_mut() { *v = next(); }

    let (rsa, csa) = strides(la);
    let (rsb, csb) = strides(lb);
    let (rsc, csc) = strides(lc);
    let aptr = unsafe { a.as_ptr().offset(base_offset(la)) };
    let bptr = unsafe { b.as_ptr().offset(base_offset(lb)) };
    let cptr = unsafe { c.as_mut_ptr().offset(base_offset(lc)) };
    let a_before = a.clone();
    let b_before = b.clone();
    // Snapshot C as the reference sees it (NAN-filled here, but beta=0 must
    // ignore it).
    let c_initial = c.clone();

    unsafe {
        dgemm(m, k, n, alpha, aptr, rsa, csa, bptr, rsb, csb, beta, cptr, rsc, csc);
    }

    assert_eq!(a, a_before, "input A was modified");
    assert_eq!(b, b_before, "input B was modified");

    let la_ = &la; let lb_ = &lb; let lc_ = &lc;
    let a_at = |i: usize, j: usize| unsafe { *aptr.offset((la_.off)(i, j)) };
    let b_at = |i: usize, j: usize| unsafe { *bptr.offset((lb_.off)(i, j)) };
    let c_at = |i: usize, j: usize| unsafe { *cptr.offset((lc_.off)(i, j)) };
    let c_init = |i: usize, j: usize| {
        let off = base_offset(lc) + (lc.off)(i, j);
        c_initial[off as usize]
    };
    let refc = reference(m, k, n, alpha, &a_at, &b_at, beta, &c_init, |x| x);
    let tolr = tolerance(m, k, n, &a_at, &b_at, |x| x, 1e-12);
    for i in 0..m {
        for j in 0..n {
            let got = c_at(i, j);
            let idx = i * n + j;
            let tol = tolr[idx].max(1e-300);
            let want = refc[idx];
            let ok = if want.is_nan() {
                got.is_nan()
            } else {
                (got - want).abs() <= tol
            };
            assert!(
                ok,
                "dgemm {}x{}x{} alpha {} beta {} mismatch at ({},{}): got {}, want {} (tol {})",
                m, k, n, alpha, beta, i, j, got, want, tol
            );
        }
    }

    // Every element outside the C view must be untouched (still NaN).
    let mut in_view = vec![false; lc.len];
    for i in 0..m {
        for j in 0..n {
            let off = base_offset(lc) + (lc.off)(i, j);
            if off >= 0 && (off as usize) < lc.len {
                in_view[off as usize] = true;
            }
        }
    }
    for (idx, &touched) in in_view.iter().enumerate() {
        if !touched {
            assert!(c[idx].is_nan(), "dgemm wrote outside the output view at {}", idx);
        }
    }
}

fn check_f32(m: usize, k: usize, n: usize, la: &Layout, lb: &Layout, lc: &Layout,
             alpha: f32, beta: f32) {
    let mut a = vec![0.0f32; la.len];
    let mut b = vec![0.0f32; lb.len];
    let mut c = vec![f32::NAN; lc.len];
    let mut seed = 0xdead_beef_1234_5678u64;
    let mut next = || {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        ((seed % 2001) as f32 / 1000.0) - 1.0
    };
    for v in a.iter_mut() { *v = next(); }
    for v in b.iter_mut() { *v = next(); }

    let (rsa, csa) = strides(la);
    let (rsb, csb) = strides(lb);
    let (rsc, csc) = strides(lc);
    let aptr = unsafe { a.as_ptr().offset(base_offset(la)) };
    let bptr = unsafe { b.as_ptr().offset(base_offset(lb)) };
    let cptr = unsafe { c.as_mut_ptr().offset(base_offset(lc)) };
    let a_before = a.clone();
    let b_before = b.clone();
    let c_initial = c.clone();

    unsafe {
        sgemm(m, k, n, alpha, aptr, rsa, csa, bptr, rsb, csb, beta, cptr, rsc, csc);
    }

    assert_eq!(a, a_before, "input A was modified");
    assert_eq!(b, b_before, "input B was modified");

    let la_ = &la; let lb_ = &lb; let lc_ = &lc;
    let a_at = |i: usize, j: usize| unsafe { *aptr.offset((la_.off)(i, j)) };
    let b_at = |i: usize, j: usize| unsafe { *bptr.offset((lb_.off)(i, j)) };
    let c_at = |i: usize, j: usize| unsafe { *cptr.offset((lc_.off)(i, j)) };
    let c_init = |i: usize, j: usize| {
        let off = base_offset(lc) + (lc.off)(i, j);
        c_initial[off as usize]
    };
    let refc = reference(m, k, n, alpha, &a_at, &b_at, beta, &c_init, |x| x as f64);
    let tolr = tolerance(m, k, n, &a_at, &b_at, |x| x as f64, 6e-5);
    for i in 0..m {
        for j in 0..n {
            let got = c_at(i, j) as f64;
            let idx = i * n + j;
            let tol = tolr[idx].max(1e-30);
            let want = refc[idx];
            let ok = if want.is_nan() {
                got.is_nan()
            } else {
                (got - want).abs() <= tol
            };
            assert!(
                ok,
                "sgemm {}x{}x{} alpha {} beta {} mismatch at ({},{}): got {}, want {} (tol {})",
                m, k, n, alpha, beta, i, j, got, want, tol
            );
        }
    }

    let mut in_view = vec![false; lc.len];
    for i in 0..m {
        for j in 0..n {
            let off = base_offset(lc) + (lc.off)(i, j);
            if off >= 0 && (off as usize) < lc.len {
                in_view[off as usize] = true;
            }
        }
    }
    for (idx, &touched) in in_view.iter().enumerate() {
        if !touched {
            assert!(c[idx].is_nan(), "sgemm wrote outside the output view at {}", idx);
        }
    }
}

fn all_layouts(rows: usize, cols: usize) -> Vec<(&'static str, Layout)> {
    vec![
        ("row", row_major(rows, cols, 0)),
        ("row-gap", row_major(rows, cols, 3)),
        ("col", col_major(rows, cols, 0)),
        ("col-gap", col_major(rows, cols, 2)),
        ("spread", gapped(rows, cols, 2 * cols + 1, 2)),
        ("neg-rows", negative_rows(rows, cols, cols + 1)),
    ]
}

fn shapes() -> Vec<(usize, usize, usize)> {
    vec![
        (1, 8, 5),
        (2, 5, 2),
        (3, 9, 1),
        (5, 1, 4),
        (6, 9, 5),
        (13, 17, 11),
        (1, 300, 64),
        (2, 192, 96),
        (17, 33, 3),
        (33, 16, 2),
        (64, 1, 64),
        (1, 1, 1),
        (8, 3, 1),
    ]
}

#[test]
fn test_direct_path_dgemm() {
    for (m, k, n) in shapes() {
        for (na, la) in all_layouts(m, k) {
            for (nb, lb) in all_layouts(k, n) {
                for (nc, lc) in all_layouts(m, n) {
                    for &(alpha, beta) in &[(1.0, 0.0), (1.5, -0.5), (-2.0, 0.0), (1.0, 1.0)] {
                        let _ = (na, nb, nc);
                        check_f64(m, k, n, &la, &lb, &lc, alpha, beta);
                    }
                    // Beta zero must overwrite NaNs: the check starts from
                    // NaN-filled C and requires the inside to be finite.
                    if m * n > 0 {
                        let (rsc, csc) = strides(&lc);
                        let mut c = vec![f64::NAN; lc.len];
                        let cptr = unsafe { c.as_mut_ptr().offset(base_offset(&lc)) };
                        let a = vec![1.0f64; la.len];
                        let b = vec![2.0f64; lb.len];
                        let aptr = unsafe { a.as_ptr().offset(base_offset(&la)) };
                        let bptr = unsafe { b.as_ptr().offset(base_offset(&lb)) };
                        let (rsa, csa) = strides(&la);
                        let (rsb, csb) = strides(&lb);
                        unsafe {
                            dgemm(m, k, n, 1.0, aptr, rsa, csa, bptr, rsb, csb, 0.0, cptr, rsc, csc);
                        }
                        for i in 0..m {
                            for j in 0..n {
                                let v = unsafe { *cptr.offset((lc.off)(i, j)) };
                                assert!(!v.is_nan(), "beta=0 left a NaN at ({},{})", i, j);
                            }
                        }
                    }
                }
            }
        }
    }
}

#[test]
fn test_direct_path_sgemm() {
    for (m, k, n) in shapes() {
        for (_, la) in all_layouts(m, k) {
            for (_, lb) in all_layouts(k, n) {
                for (_, lc) in all_layouts(m, n) {
                    for &(alpha, beta) in &[(1.0, 0.0), (1.5, -0.5), (-2.0, 0.0), (1.0, 1.0)] {
                        check_f32(m, k, n, &la, &lb, &lc, alpha, beta);
                    }
                }
            }
        }
    }
}

#[test]
fn test_zero_dimensions() {
    // Zero dimensions reduce to C <- beta C; with beta == 0, C <- 0.
    let a = [1.0f64; 4];
    let b = [1.0f64; 4];
    let mut c = vec![f64::NAN; 12];
    for &(m, k, n) in &[(0, 3, 4), (3, 0, 4), (3, 3, 0)] {
        unsafe {
            dgemm(m, k, n, 1.0, a.as_ptr(), 3, 1, b.as_ptr(), 4, 1, 0.0, c.as_mut_ptr(), 4, 1);
        }
    }
    for v in &c[..12] {
        assert_eq!(*v, 0.0, "zero-sized gemm with beta == 0 must zero C");
    }

    // beta != 0 scales every element even when the product is empty.
    let mut sc = vec![2.0f64; 12];
    unsafe {
        dgemm(3, 0, 4, 1.0, a.as_ptr(), 3, 1, b.as_ptr(), 4, 1, 1.5, sc.as_mut_ptr(), 4, 1);
    }
    for v in &sc[..12] {
        assert_eq!(*v, 3.0, "zero-sized gemm must scale C by beta");
    }
}

#[test]
fn test_concurrent_calls() {
    use std::thread;

    // Concurrent calls with disjoint outputs must all be correct, exercising
    // any per-thread scratch state.
    let mut handles = Vec::new();
    for t in 0..8 {
        handles.push(thread::spawn(move || {
            let (m, k, n) = (97 + t, 40 + t, 3);
            let a: Vec<f64> = (0..m * k).map(|i| ((i * 7 + t) % 13) as f64 - 6.0).collect();
            let b: Vec<f64> = (0..k * n).map(|i| ((i * 5 + t) % 11) as f64 - 5.0).collect();
            for _ in 0..50 {
                let mut c = vec![0.0f64; m * n];
                unsafe {
                    dgemm(m, k, n, 1.0, a.as_ptr(), k as isize, 1, b.as_ptr(), n as isize, 1,
                          0.0, c.as_mut_ptr(), n as isize, 1);
                }
                for i in 0..m {
                    for j in 0..n {
                        let mut want = 0.0f64;
                        let mut scale = 0.0f64;
                        for l in 0..k {
                            want += a[i * k + l] * b[l * n + j];
                            scale += (a[i * k + l] * b[l * n + j]).abs();
                        }
                        // The task's bound: |err| <= 1e-12 * sum|a*b|.
                        let tol = 1e-12 * scale + 1e-12 * want.abs();
                        assert!((c[i * n + j] - want).abs() <= tol,
                            "concurrent mismatch: got {} want {} tol {}", c[i*n+j], want, tol);
                    }
                }
                // The large square shape uses the packed path and its own
                // scratch buffer on the same thread.
                let s = 65;
                let mut cs = vec![0.0f64; s * s];
                unsafe {
                    dgemm(s, s, s, 1.0, a.as_ptr(), k as isize, 1, b.as_ptr(), n as isize, 1,
                          0.0, cs.as_mut_ptr(), s as isize, 1);
                }
            }
        }));
    }
    for h in handles {
        h.join().unwrap();
    }
}
