use ndarray::{concatenate, prelude::*, s};

use crate::{
    ndarrayext::{diff, to_2d},
    sprsext, Real, RealRef, Result,
};

use super::{CubicSmoothingSpline, NdSpline};

impl<'a, T, D> CubicSmoothingSpline<'a, T, D>
where
    T: Real<T>,
    for<'r> &'r T: RealRef<&'r T, T>,
    D: Dimension,
{
    pub(super) fn make_spline(&mut self) -> Result<()> {
        // todo!();
        let one = T::one();
        let two = T::from::<f64>(2.0).unwrap();
        let three = T::from::<f64>(3.0).unwrap();
        let six = T::from::<f64>(6.0).unwrap();

        let breaks = self.x;

        let weights_default = Array1::ones(breaks.raw_dim());
        let weights = self
            .weights
            .map(|v| v.reborrow()) // without it we will get an error: "[E0597] `weights_default` does not live long enough"
            .unwrap_or_else(|| weights_default.view());

        let dx = diff(breaks.view(), None);

        let axis = self.axis.unwrap_or_else(|| Axis(self.y.ndim() - 1));
        self.axis = Some(axis);

        let y = to_2d(self.y.view(), axis)?;

        let pcount = breaks.len();

        // The corner case for Nx2 data (2 data points)
        if pcount == 2 {
            let yi = y.slice(s![.., 0i32]).insert_axis(Axis(1));
            let dydx = diff(y.view(), Some(Axis(1))) / &dx;
            drop(dx);
            let coeffs = concatenate![Axis(1), dydx, yi];

            self.smooth = Some(one);
            self.spline = Some(NdSpline::new(breaks, coeffs));

            return Ok(());
        }

        // General computing cubic smoothing spline for NxM data (3 and more data points)
        let n_sys = pcount - 2;

        // The system matrix is `6 p QtwQ + (1 - p) R` (times `1 / (1 - p)`, see
        // below).  `QtwQ = Qt W^-1 Qt^T` is pentadiagonal and `R` tridiagonal,
        // so the matrix is symmetric positive-definite with bandwidth 2.
        // Assemble its three upper diagonals directly instead of forming and
        // multiplying sparse matrices; this is both faster and exactly the
        // same arithmetic when `mu` is moderate.
        let odx = Array1::from_shape_fn(pcount - 1, |i| one / dx[i]);

        // QtwQ's diagonals for the (pcount - 2) x (pcount - 2) system.
        // QtwQ = sum_k (Qt W^-1 Qt^T); its entries are computed from the three
        // diagonals of Qt (lengths pcount-1, pcount, pcount-1) scaled by 1/w.
        let mut qtwq_d0 = vec![T::zero(); n_sys];
        let mut qtwq_d1 = vec![T::zero(); n_sys.saturating_sub(1)];
        let mut qtwq_d2 = vec![T::zero(); n_sys.saturating_sub(2)];

        {
            // Columns of Qt are indexed by the pcount data points; row r of
            // Qt has entries at columns r, r+1, r+2:
            //   a_r = 1/dx[r], b_r = -(1/dx[r] + 1/dx[r+1]), c_r = 1/dx[r+1].
            // (QtwQ)[i][j] = sum_k Qt[i][k] Qt[j][k] / w[k].
            let a = |r: usize| odx[r];
            let b = |r: usize| -(odx[r] + odx[r + 1]);
            let c = |r: usize| odx[r + 1];

            for i in 0..n_sys {
                // Diagonal (j = i).
                let mut d0 = a(i) * a(i) * (one / weights[i]);
                d0 += b(i) * b(i) * (one / weights[i + 1]);
                d0 += c(i) * c(i) * (one / weights[i + 2]);
                qtwq_d0[i] = d0;

                // First super-diagonal (j = i + 1).  Rows i and i+1 of Qt
                // overlap in columns i+1 and i+2:
                //   k = i+1: b(i) * a(i+1) / w[i+1]
                //   k = i+2: c(i) * b(i+1) / w[i+2]
                if i + 1 < n_sys {
                    let mut d1 = b(i) * a(i + 1) * (one / weights[i + 1]);
                    d1 += c(i) * b(i + 1) * (one / weights[i + 2]);
                    qtwq_d1[i] = d1;
                }

                // Second super-diagonal (j = i + 2).  Rows i and i+2 of Qt
                // overlap in column i+2 only: c(i) * a(i+2) / w[i+2].
                if i + 2 < n_sys {
                    let d2 = c(i) * a(i + 2) * (one / weights[i + 2]);
                    qtwq_d2[i] = d2;
                }
            }
        }

        // R's diagonals: R[i][i] = 2(dx[i+1] + dx[i]), R[i][i+1] = dx[i+1].
        let r_d0 = Array1::from_shape_fn(n_sys, |i| (dx[i + 1] + dx[i]) * two);
        let r_d1 = Array1::from_shape_fn(n_sys.saturating_sub(1), |i| dx[i + 1]);

        let trace_qtwq: T = qtwq_d0.iter().fold(T::zero(), |acc, v| acc + *v);
        let trace_r: T = r_d0.iter().fold(T::zero(), |acc, v| acc + *v);

        // The smoothing parameter is `p = 1 / (1 + mu)` with `mu = (1 - p) / p`.
        //
        // Carrying `mu` instead of `p` around keeps the smoothing term alive
        // when `p` is so close to one that it rounds to `1.0` in the working
        // precision.  That happens whenever the data sites are given in small
        // units (metres, picometres, ...): the automatically selected `mu` is
        // proportional to the cube of the site scale, so a small scale gives a
        // huge `mu` and a `p` indistinguishable from one, which silently turns
        // the smoothing spline into an interpolant.
        //
        // `mu` is exactly the quantity the automatic selection uses, it is
        // invariant under a uniform scaling of the weights and it scales as the
        // cube of a uniform scaling of the data sites.
        let (mu, smooth) = match self.smooth {
            Some(s) => {
                let mu = if s >= one {
                    T::zero()
                } else if s <= T::zero() {
                    T::infinity()
                } else {
                    (one - s) / s
                };
                (mu, s)
            }
            None => {
                let mu = trace_r / (six * trace_qtwq);
                let smooth = one / (one + mu);
                (mu, smooth)
            }
        };

        // The system `6(1-p)QtwQ + pR` multiplied by `1 + mu` is
        // `6 mu QtwQ + R`.  When `mu` is large this form would overflow, so the
        // system is divided by `mu` instead.
        let (qtwq_scale, r_scale, b_scale) = if mu <= one {
            (six * mu, one, one + mu)
        } else if mu.is_infinite() {
            (six, T::zero(), one)
        } else {
            let inv_mu = one / mu;
            (six, inv_mu, one + inv_mu)
        };

        let d0 = Array1::from_shape_fn(n_sys, |i| qtwq_d0[i] * qtwq_scale + r_d0[i] * r_scale);
        let d1 = Array1::from_shape_fn(n_sys.saturating_sub(1), |i| {
            qtwq_d1[i] * qtwq_scale + r_d1[i] * r_scale
        });
        let d2 = Array1::from_shape_fn(n_sys.saturating_sub(2), |i| qtwq_d2[i] * qtwq_scale);

        drop(qtwq_d0);
        drop(qtwq_d1);
        drop(qtwq_d2);

        // Right-hand side: row i is (y[i+2] - y[i+1])/dx[i+1] - (y[i+1] - y[i])/dx[i],
        // scaled by `b_scale`; one column per data channel.
        let nchan = y.nrows();
        let np = pcount - 1;
        let mut coeffs = Array2::<T>::zeros((nchan, 4 * np));

        let mut y_work = vec![T::zero(); n_sys];
        let mut x_work = vec![T::zero(); n_sys];
        let mut rhs = vec![T::zero(); n_sys];
        let mut yi = vec![T::zero(); pcount];
        let mut d1v = vec![T::zero(); np];
        let mut row_buf = vec![T::zero(); pcount];

        let band = sprsext::BandLdl::factor(
            d0.as_slice().unwrap(),
            d1.as_slice().unwrap(),
            d2.as_slice().unwrap(),
        );

        // 6 * (1 - p) = 6 * mu / (1 + mu).  Evaluated from `mu` so it does not
        // suffer the cancellation of `1 - p` when `p` is close to one.
        let s1 = if mu.is_infinite() {
            six
        } else {
            six * (mu / (one + mu))
        };

        let w_inv = weights.mapv(|v| one / v);
        let w_inv_s = w_inv.as_slice().unwrap();
        let dx_s = dx.as_slice().unwrap();
        let coeffs_s = coeffs.as_slice_mut().unwrap();
        let stride = 4 * np;

        // For each channel: solve for the second derivatives, then immediately
        // assemble the four coefficient blocks.  Working with flat slices keeps
        // this loop free of scattered 2-d indexing, which matters a lot when the
        // grid path feeds in thousands of channels at once.
        //
        // The assembly mirrors the original vectorised formulation exactly:
        //   u   = [0, usol, 0]                 (pcount values)
        //   d1  = diff(u) / dx                 (pcount - 1 values)
        //   d2  = diff([0, d1, 0])             (pcount values)
        //   yi  = y - (1/w) * s1 * d2
        //   c3  = [0, usol * smooth, 0]        (pcount values)
        //   p1  = diff(c3) / dx,  p2 = 3 c3[:-1]
        //   p3  = diff(yi) / dx - (2 c3[:-1] + c3[1:]) * dx,  p4 = yi[:-1]
        for c in 0..nchan {
            let y_row = y.row(c);
            let y_slice = y_row.as_slice();

            // dydx values, computed on the fly exactly as
            // `diff(y) / dx` would have produced them.
            let dydx_at = |i: usize| -> T {
                let (lo, hi) = match y_slice {
                    Some(s) => (s[i], s[i + 1]),
                    None => (y_row[i], y_row[i + 1]),
                };
                (hi - lo) / dx_s[i]
            };

            for (i, r) in rhs.iter_mut().enumerate() {
                *r = (dydx_at(i + 1) - dydx_at(i)) * b_scale;
            }

            match &band {
                Some(ldl) => ldl.solve(&rhs, &mut y_work, &mut x_work),
                None => {
                    // Fallback for a matrix the band solver cannot factor
                    // (never expected for a valid positive-definite system).
                    let a = sprsext::BandLdl::<T>::to_sparse(d0.view(), d1.view(), d2.view());
                    let b = Array2::from_shape_fn((n_sys, 1), |(i, _)| rhs[i]);
                    let xs = sprsext::solve(&a, &b);
                    for i in 0..n_sys {
                        x_work[i] = xs[[i, 0]];
                    }
                }
            }

            if y_slice.is_none() {
                for i in 0..pcount {
                    row_buf[i] = y_row[i];
                }
            }
            let ys: &[T] = y_slice.unwrap_or(&row_buf);

            // d1[i] = (u[i+1] - u[i]) / dx[i] with u = [0, x_work, 0].
            for i in 0..np {
                let lo = if i == 0 { T::zero() } else { x_work[i - 1] };
                let hi = if i == n_sys { T::zero() } else { x_work[i] };
                d1v[i] = (hi - lo) / dx_s[i];
            }
            // d2[k] = d1[k] - d1[k-1] with zero padding on both sides.
            for k in 0..pcount {
                let lo = if k == 0 { T::zero() } else { d1v[k - 1] };
                let hi = if k == np { T::zero() } else { d1v[k] };
                yi[k] = ys[k] - w_inv_s[k] * s1 * (hi - lo);
            }

            // c3 = [0, x_work * smooth, 0]
            let c3_at = |i: usize| -> T {
                if i == 0 || i == n_sys + 1 {
                    T::zero()
                } else {
                    x_work[i - 1] * smooth
                }
            };

            let out = &mut coeffs_s[c * stride..(c + 1) * stride];
            for i in 0..np {
                let c3_i = c3_at(i);
                let c3_i1 = c3_at(i + 1);
                out[i] = (c3_i1 - c3_i) / dx_s[i];
                out[np + i] = c3_i * three;
                out[2 * np + i] = (yi[i + 1] - yi[i]) / dx_s[i] - (c3_i * two + c3_i1) * dx_s[i];
                out[3 * np + i] = yi[i];
            }
        }

        self.smooth = Some(smooth);
        self.spline = Some(NdSpline::new(breaks, coeffs));

        Ok(())
    }
}
