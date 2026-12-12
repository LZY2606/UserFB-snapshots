//! Regression tests for unit/scale invariance, absolute coordinates, the
//! weighted least-squares moment conditions and multi-channel/grid handling.

use csaps::{CubicSmoothingSpline, GridCubicSmoothingSpline};
use ndarray::{Array1, Array2};

fn base_x(n: usize) -> Array1<f64> {
    Array1::from_shape_fn(n, |i| 1.0 + i as f64 * 0.31 + ((i * 13) % 7) as f64 * 0.03)
}

fn base_y(nchan: usize, n: usize) -> Array2<f64> {
    Array2::from_shape_fn((nchan, n), |(c, i)| {
        (i as f64 * (0.17 + 0.06 * c as f64)).sin() + ((i * 7 + c) % 13) as f64 * 0.04
    })
}

fn max_abs_diff(a: &Array2<f64>, b: &Array2<f64>) -> f64 {
    a.iter()
        .zip(b.iter())
        .map(|(u, v)| (u - v).abs())
        .fold(0.0f64, f64::max)
}

/// The automatically selected smoothing parameter must be exactly
/// `1 / (1 + tr(R) / (6 tr(QtwQ)))`, computed independently here.
fn auto_smooth_reference(x: &[f64], w: &[f64]) -> f64 {
    let pcount = x.len();
    let np = pcount - 1;
    let n = pcount - 2;
    let dx: Vec<f64> = (0..np).map(|i| x[i + 1] - x[i]).collect();

    let tr_r: f64 = (0..n).map(|i| 2.0 * (dx[i + 1] + dx[i])).sum();
    let mut tr_q = 0.0;
    for i in 0..n {
        tr_q += (1.0 / dx[i]) * (1.0 / dx[i]) / w[i];
        tr_q += (1.0 / dx[i] + 1.0 / dx[i + 1]).powi(2) / w[i + 1];
        tr_q += (1.0 / dx[i + 1]) * (1.0 / dx[i + 1]) / w[i + 2];
    }
    let mu = tr_r / (6.0 * tr_q);
    1.0 / (1.0 + mu)
}

#[test]
fn auto_smooth_matches_definition_across_scales() {
    let n = 45;
    let x = base_x(n);
    let y = base_y(2, n);
    let w = Array1::from_shape_fn(n, |i| 0.3 + ((i * 5) % 9) as f64 * 0.15);

    for &c in &[1e-15f64, 1e-9, 1e-3, 1.0, 1e3, 1e9] {
        for &wk in &[1e-9f64, 1.0, 1e9] {
            let xs = &x * c;
            let ws = &w * wk;
            let sp = CubicSmoothingSpline::new(&xs, &y)
                .with_weights(&ws)
                .make()
                .unwrap();
            let want = auto_smooth_reference(xs.as_slice().unwrap(), ws.as_slice().unwrap());
            let got = sp.smooth().unwrap();
            // `p` may legitimately round to 1 for small x scales; then the
            // reference does too, and the relative comparison below is fine.
            let rel = if want > 0.0 {
                (got - want).abs() / want
            } else {
                (got - want).abs()
            };
            assert!(
                rel <= 1e-12,
                "auto smooth mismatch at x*{c:e} w*{wk:e}: got {got:e}, want {want:e}"
            );
        }
    }
}

#[test]
fn fit_is_invariant_to_site_scaling() {
    let n = 50;
    let x = base_x(n);
    let y = base_y(3, n);
    let w = Array1::from_shape_fn(n, |i| 0.3 + ((i * 5) % 9) as f64 * 0.15);
    let xi = Array1::linspace(x[0], x[n - 1], 211);

    let reference = CubicSmoothingSpline::new(&x, &y)
        .with_weights(&w)
        .make()
        .unwrap()
        .evaluate(&xi)
        .unwrap();

    for &c in &[1e-15f64, 1e-9, 1e-3, 1e3, 1e9] {
        let xs = &x * c;
        let xis = &xi * c;
        let fitted = CubicSmoothingSpline::new(&xs, &y)
            .with_weights(&w)
            .make()
            .unwrap()
            .evaluate(&xis)
            .unwrap();
        let diff = max_abs_diff(&reference, &fitted);
        assert!(diff <= 1e-9, "site scale {c:e} changed the fit by {diff:e}");
    }
}

#[test]
fn fit_is_invariant_to_weight_scaling() {
    let n = 50;
    let x = base_x(n);
    let y = base_y(3, n);
    let w = Array1::from_shape_fn(n, |i| 0.3 + ((i * 5) % 9) as f64 * 0.15);
    let xi = Array1::linspace(x[0], x[n - 1], 211);

    let reference = CubicSmoothingSpline::new(&x, &y)
        .with_weights(&w)
        .make()
        .unwrap()
        .evaluate(&xi)
        .unwrap();

    for &k in &[1e-15f64, 1e-9, 1e9, 1e15] {
        let wk = &w * k;
        let fitted = CubicSmoothingSpline::new(&x, &y)
            .with_weights(&wk)
            .make()
            .unwrap()
            .evaluate(&xi)
            .unwrap();
        let diff = max_abs_diff(&reference, &fitted);
        assert!(
            diff <= 1e-9,
            "weight scale {k:e} changed the fit by {diff:e}"
        );
    }
}

#[test]
fn fit_is_invariant_to_site_translation() {
    let n = 50;
    let x = base_x(n);
    let y = base_y(2, n);
    let xi = Array1::linspace(x[0], x[n - 1], 211);

    let reference = CubicSmoothingSpline::new(&x, &y)
        .make()
        .unwrap()
        .evaluate(&xi)
        .unwrap();

    for &b in &[1e3f64, 2.75e3, 1e6] {
        let xb = &x + b;
        let xib = &xi + b;
        let fitted = CubicSmoothingSpline::new(&xb, &y)
            .make()
            .unwrap()
            .evaluate(&xib)
            .unwrap();
        let diff = max_abs_diff(&reference, &fitted);
        // The residual is dominated by the rounding of the input coordinates
        // themselves (the spacing contributes an ulp of the offset).
        assert!(diff <= 1e-9, "site shift {b:e} changed the fit by {diff:e}");
    }
}

#[test]
fn absolute_depth_and_epoch_sites_are_accepted() {
    // Unix timestamps with ~3 s spacing.
    let n = 80;
    let epoch = Array1::from_shape_fn(n, |i| 1_700_000_017.525_499_8 + i as f64 * 3.1);
    let y = Array2::from_shape_fn((1, n), |(_, i)| (i as f64 * 0.1).sin());
    let sp = CubicSmoothingSpline::new(&epoch, &y).make().unwrap();
    let fitted = sp.evaluate(&epoch).unwrap();
    assert!(fitted.iter().all(|v| v.is_finite()));

    // Absolute wireline depth starting at 2750 m with sub-millimetre spacing.
    let depth = Array1::from_shape_fn(n, |i| 2_750.0 + i as f64 * 0.000_3);
    let sp = CubicSmoothingSpline::new(&depth, &y).make().unwrap();
    let fitted = sp.evaluate(&depth).unwrap();
    assert!(fitted.iter().all(|v| v.is_finite()));
}

#[test]
fn weighted_residual_moments_vanish() {
    let n = 60;
    let y = base_y(3, n);
    let w = Array1::from_shape_fn(n, |i| 0.3 + ((i * 5) % 9) as f64 * 0.15);

    for &c in &[1.0f64, 1e-9, 1e9] {
        for &k in &[1.0f64, 1e-9, 1e9] {
            let x = &base_x(n) * c;
            let ws = &w * k;
            let sp = CubicSmoothingSpline::new(&x, &y)
                .with_weights(&ws)
                .make()
                .unwrap();
            let fitted = sp.evaluate(&x).unwrap();

            let mut sum0 = 0.0f64;
            let mut sum1 = 0.0f64;
            let mut scale0 = 0.0f64;
            let mut scale1 = 0.0f64;
            for ch in 0..y.nrows() {
                for i in 0..n {
                    let r = y[[ch, i]] - fitted[[ch, i]];
                    let t = x[i] - x[0];
                    sum0 += ws[i] * r;
                    sum1 += ws[i] * t * r;
                    scale0 += (ws[i] * r).abs();
                    scale1 += (ws[i] * t * r).abs();
                }
            }
            let rel0 = (sum0 / scale0.max(1e-300)).abs();
            let rel1 = (sum1 / scale1.max(1e-300)).abs();
            assert!(
                rel0 <= 1e-10,
                "sum(w*r) not zero at x*{c:e} w*{k:e}: {rel0:e}"
            );
            assert!(
                rel1 <= 1e-10,
                "sum(w*x*r) not zero at x*{c:e} w*{k:e}: {rel1:e}"
            );
        }
    }
}

#[test]
fn grid_on_displaced_and_scaled_axes() {
    let n0 = 25;
    let n1 = 29;
    let gx0 = Array1::from_shape_fn(n0, |i| 0.5 + i as f64 * 0.7 + ((i * 3) % 5) as f64 * 0.02);
    let gx1 = Array1::from_shape_fn(n1, |i| 0.2 + i as f64 * 1.3 + ((i * 7) % 6) as f64 * 0.03);
    let y = Array2::from_shape_fn((n0, n1), |(i, j)| {
        (i as f64 * 0.15).sin() * (j as f64 * 0.11).cos() + ((i * 7 + j * 11) % 29) as f64 * 0.02
    });
    let gi0 = Array1::linspace(gx0[0], gx0[n0 - 1], 43);
    let gi1 = Array1::linspace(gx1[0], gx1[n1 - 1], 51);

    let reference = GridCubicSmoothingSpline::new(&[gx0.view(), gx1.view()], &y)
        .make()
        .unwrap()
        .evaluate(&[gi0.view(), gi1.view()])
        .unwrap();

    // Absolute depth / wavelength axes (start well away from zero).
    let x0 = &gx0 + 2_750.0;
    let x1 = &gx1 + 1_550.0;
    let q0 = &gi0 + 2_750.0;
    let q1 = &gi1 + 1_550.0;
    let fitted = GridCubicSmoothingSpline::new(&[x0.view(), x1.view()], &y)
        .make()
        .unwrap()
        .evaluate(&[q0.view(), q1.view()])
        .unwrap();
    let diff = max_abs_diff(&reference, &fitted);
    assert!(diff <= 1e-9, "grid translation changed the fit by {diff:e}");

    // Uniform unit change on both axes.
    for &c in &[1e-9f64, 1e6] {
        let sx0 = &gx0 * c;
        let sx1 = &gx1 * c;
        let s0 = &gi0 * c;
        let s1 = &gi1 * c;
        let fitted = GridCubicSmoothingSpline::new(&[sx0.view(), sx1.view()], &y)
            .make()
            .unwrap()
            .evaluate(&[s0.view(), s1.view()])
            .unwrap();
        let diff = max_abs_diff(&reference, &fitted);
        assert!(diff <= 1e-9, "grid scale {c:e} changed the fit by {diff:e}");
    }
}

#[test]
fn grid_auto_smooth_matches_per_axis_definition() {
    let n0 = 18;
    let n1 = 22;
    let gx0 = Array1::from_shape_fn(n0, |i| 0.5 + i as f64 * 0.7 + ((i * 3) % 5) as f64 * 0.02);
    let gx1 = Array1::from_shape_fn(n1, |i| 0.2 + i as f64 * 1.3 + ((i * 7) % 6) as f64 * 0.03);
    let y = Array2::from_shape_fn((n0, n1), |(i, j)| {
        (i as f64 * 0.15).sin() * (j as f64 * 0.11).cos()
    });
    let ones0: Vec<f64> = vec![1.0; n0];
    let ones1: Vec<f64> = vec![1.0; n1];

    let sp = GridCubicSmoothingSpline::new(&[gx0.view(), gx1.view()], &y)
        .make()
        .unwrap();

    // The automatic parameter depends only on the sites and weights of its
    // axis, so both entries must equal the plain definition on that axis.
    let want0 = auto_smooth_reference(gx0.as_slice().unwrap(), &ones0);
    let want1 = auto_smooth_reference(gx1.as_slice().unwrap(), &ones1);
    let got0 = sp.smooth()[0].unwrap();
    let got1 = sp.smooth()[1].unwrap();
    assert!((got0 - want0).abs() <= 1e-12 * want0.abs().max(1e-300));
    assert!((got1 - want1).abs() <= 1e-12 * want1.abs().max(1e-300));
}

#[test]
fn manual_smooth_parameter_is_preserved() {
    let n = 20;
    let x = base_x(n);
    let y = base_y(2, n);
    for &s in &[0.0f64, 0.25, 0.5, 0.9, 1.0] {
        let sp = CubicSmoothingSpline::new(&x, &y)
            .with_smooth(s)
            .make()
            .unwrap();
        assert_eq!(sp.smooth().unwrap(), s);
    }
}

#[test]
fn interpolation_at_smooth_one_passes_through_data() {
    let n = 20;
    let x = base_x(n);
    let y = base_y(2, n);
    let fitted = CubicSmoothingSpline::new(&x, &y)
        .with_smooth(1.0)
        .make()
        .unwrap()
        .evaluate(&x)
        .unwrap();
    let diff = max_abs_diff(&y, &fitted);
    assert!(diff <= 1e-12, "s=1 is not interpolating: {diff:e}");
}

#[test]
fn straight_line_at_smooth_zero() {
    let n = 20;
    let x = base_x(n);
    let y = base_y(1, n);
    let sp = CubicSmoothingSpline::new(&x, &y)
        .with_smooth(0.0)
        .make()
        .unwrap();
    let fitted = sp.evaluate(&x).unwrap();
    assert!(fitted.iter().all(|v| v.is_finite()));
    // The fitted values must now be collinear: second differences vanish.
    let np = n - 1;
    let dx: Vec<f64> = (0..np).map(|i| x[i + 1] - x[i]).collect();
    for i in 0..np - 1 {
        let s0 = (fitted[[0, i + 1]] - fitted[[0, i]]) / dx[i];
        let s1 = (fitted[[0, i + 2]] - fitted[[0, i + 1]]) / dx[i + 1];
        assert!((s0 - s1).abs() <= 1e-9 * s0.abs().max(1.0));
    }
}
