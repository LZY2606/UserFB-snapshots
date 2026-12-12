use std::iter::FromIterator;

use ndarray::prelude::*;

use sprs::{CsMat, IndPtrBase, Shape, TriMat};
use sprs_ldl::LdlNumeric;

use crate::Real;

/// LDL^T factorization of a symmetric positive definite banded matrix with
/// half-bandwidth 2 (five diagonals).
///
/// The smoothing spline systems built by this crate are always of this shape:
/// the matrix is a linear combination of a pentadiagonal `QtwQ` and a
/// tridiagonal `R`.  Factorizing such a matrix directly is dramatically faster
/// than a general sparse factorization and, unlike a dense solver, costs
/// `O(n)`.
pub struct BandLdl<T> {
    d: Vec<T>,
    l1: Vec<T>,
    l2: Vec<T>,
}

impl<T> BandLdl<T>
where
    T: Real<T>,
{
    /// Factorizes the symmetric matrix given by its main diagonal `d0`,
    /// first super-diagonal `d1` and second super-diagonal `d2`.
    ///
    /// Returns `None` if a pivot is not finite or is zero, in which case the
    /// caller should fall back to the general sparse solver.
    pub fn factor(d0: &[T], d1: &[T], d2: &[T]) -> Option<Self> {
        let n = d0.len();
        let mut d = vec![T::zero(); n];
        let mut l1 = vec![T::zero(); n.saturating_sub(1)];
        let mut l2 = vec![T::zero(); n.saturating_sub(2)];

        for i in 0..n {
            let mut di = d0[i];
            if i >= 1 {
                di -= l1[i - 1] * l1[i - 1] * d[i - 1];
            }
            if i >= 2 {
                di -= l2[i - 2] * l2[i - 2] * d[i - 2];
            }
            // A valid smoothing system is positive definite, so every pivot
            // must stay positive.  Bail out otherwise; the caller falls back
            // to the general sparse solver.
            if di <= T::zero() || !di.is_finite() {
                return None;
            }
            d[i] = di;

            if i + 1 < n {
                let mut v = d1[i];
                if i >= 1 {
                    v -= l2[i - 1] * l1[i - 1] * d[i - 1];
                }
                l1[i] = v / d[i];
            }
            if i + 2 < n {
                l2[i] = d2[i] / d[i];
            }
        }

        Some(BandLdl { d, l1, l2 })
    }

    /// Builds the sparse matrix represented by the three upper diagonals,
    /// for the general-purpose solver fallback.
    pub fn to_sparse(d0: ArrayView1<T>, d1: ArrayView1<T>, d2: ArrayView1<T>) -> CsMat<T> {
        let n = d0.len();
        let mut tri = TriMat::<T>::new((n, n));
        for i in 0..n {
            tri.add_triplet(i, i, d0[i]);
            if i + 1 < n {
                tri.add_triplet(i, i + 1, d1[i]);
                tri.add_triplet(i + 1, i, d1[i]);
            }
            if i + 2 < n {
                tri.add_triplet(i, i + 2, d2[i]);
                tri.add_triplet(i + 2, i, d2[i]);
            }
        }
        tri.to_csr()
    }

    /// Solves `A x = b` using the factorization.
    ///
    /// `y` is scratch space of the same length as `b`.
    pub fn solve(&self, b: &[T], y: &mut [T], x: &mut [T]) {
        let n = self.d.len();

        // Forward substitution: L y = b
        for i in 0..n {
            let mut v = b[i];
            if i >= 1 {
                v -= self.l1[i - 1] * y[i - 1];
            }
            if i >= 2 {
                v -= self.l2[i - 2] * y[i - 2];
            }
            y[i] = v;
        }

        // Diagonal: D z = y
        for i in 0..n {
            y[i] /= self.d[i];
        }

        // Backward substitution: L^T x = z
        for i in (0..n).rev() {
            let mut v = y[i];
            if i + 1 < n {
                v -= self.l1[i] * x[i + 1];
            }
            if i + 2 < n {
                v -= self.l2[i] * x[i + 2];
            }
            x[i] = v;
        }
    }
}

/// Creates CSR matrix from given diagonals
///
/// The created matrix represents diagonal-like sparse matrix (DIA), but in CSR data storage
/// because sprs crate does not provide DIA matrices currently.
///
/// Kept as the reference construction of the smoothing systems; the solvers
/// used in the main path assemble those systems as fixed-band matrices
/// directly.
#[allow(dead_code)]
pub fn diags<T>(diags: Array2<T>, offsets: &[isize], shape: Shape) -> CsMat<T>
where
    T: Real<T>, // T: Clone + NdFloat
{
    let (rows, cols) = shape;

    let numel_and_indices = |offset: isize| {
        let mut i: usize = 0;
        let mut j: usize = 0;

        if offset < 0 {
            i = offset.unsigned_abs();
        } else {
            j = offset as usize;
        }

        ((rows - i).min(cols - j), i, j)
    };

    let mut mat = TriMat::<T>::new(shape);

    for (k, &offset) in offsets.iter().enumerate() {
        let (n, i, j) = numel_and_indices(offset);

        // When rows == cols or rows > cols, the function takes elements of the
        // super-diagonal from the lower part of the corresponding diag array, and
        // elements of the sub-diagonal from the upper part of the corresponding diag array.
        //
        // When rows < cols, the function does the opposite, taking elements of the
        // super-diagonal from the upper part of the corresponding diag array, and
        // elements of the sub-diagonal from the lower part of the corresponding diag array.
        let diag_row = diags.row(k);

        let row_head = || diag_row.slice(s![..n]);
        let row_tail = || diag_row.slice(s![-(n as isize)..]);

        let diag = if offset >= 0 {
            if rows >= cols {
                row_tail()
            } else {
                row_head()
            }
        } else if rows >= cols {
            row_head()
        } else {
            row_tail()
        };

        for l in 0..n {
            mat.add_triplet(l + i, l + j, diag[l]);
        }
    }

    mat.to_csr()
}

/// Returns values on k-diagonal for given sparse matrix
///
#[allow(dead_code)]
pub fn diagonal<T>(m: &CsMat<T>, k: isize) -> Array1<T>
where
    T: Real<T>,
{
    let (rows, cols) = m.shape();

    if m.is_csr() {
        diagonal_csr(k, (rows, cols), m.indptr(), m.indices(), m.data())
    } else {
        diagonal_csr(-k, (cols, rows), m.indptr(), m.indices(), m.data())
    }
}

#[allow(dead_code)]
fn diagonal_csr<T>(
    k: isize,
    shape: Shape,
    indptr: IndPtrBase<usize, &[usize]>,
    indices: &[usize],
    data: &[T],
) -> Array1<T>
where
    T: Real<T>,
{
    let (rows, cols) = shape;

    if k <= -(rows as isize) || k >= cols as isize {
        panic!("k ({}) exceeds matrix dimensions {:?}", k, shape);
    }

    let first_row = if k >= 0 { 0 } else { (-k) as usize };
    let first_col = if k >= 0 { k as usize } else { 0 };

    let diag_size = (rows - first_row).min(cols - first_col);
    let mut diag = Array1::<T>::zeros((diag_size,));

    for i in 0..diag_size {
        let row = first_row + i;
        let col = first_col + i;
        let row = indptr.outer_inds_sz(row);

        let mut diag_value = T::zero();

        for j in row.start..row.end {
            if indices[j] == col {
                diag_value += data[j];
            }
        }

        diag[i] = diag_value;
    }

    diag
}

/// Solves linear system Ax = b for symmetric CSR matrix A and dense vector(s) b
///
/// A: ref to CSR symmetric sparse matrix
/// b: MxN stack of b-vectors where M is equal to A rows/cols and N is the data dimensional
///
pub fn solve<T>(a: &CsMat<T>, b: &Array2<T>) -> Array2<T>
where
    T: Real<T>,
{
    let ncols = b.ncols();
    let mut x = Array2::<T>::zeros(b.raw_dim());

    if ncols == 0 {
        return x;
    }

    if b.nrows() == 1 {
        // Corner case: 1x1 matrix, every column is a scalar division.
        let denom = a.to_dense()[[0, 0]];
        for (mut x_col, b_col) in x.axis_iter_mut(Axis(1)).zip(b.axis_iter(Axis(1))) {
            x_col[0] = b_col[0] / denom;
        }
        return x;
    }

    // Factorize once and reuse the decomposition for every right-hand side.
    let ldl = LdlNumeric::new(a.view()).unwrap();

    for (b_col, mut x_col) in b.axis_iter(Axis(1)).zip(x.axis_iter_mut(Axis(1))) {
        let b_vec = Vec::from_iter(b_col.iter().cloned());
        let x_vec = ldl.solve(&b_vec);
        x_col.zip_mut_with(&Array1::from(x_vec), |v1, v2| *v1 = *v2);
    }

    x
}

#[cfg(test)]
mod tests {
    use ndarray::array;
    use sprs::Shape;

    use crate::sprsext;

    #[test]
    fn test_diags_1() {
        /*
            4     8     0
            1     5     9
            0     2     6
        */

        let diags = array![[1., 2., 3.], [4., 5., 6.], [7., 8., 9.],];

        let shape = (3, 3);

        let mat = sprsext::diags(diags, &[-1, 0, 1], shape);

        let mat_expected = sprs::TriMat::<f64>::from_triplets(
            shape,
            vec![0, 1, 0, 1, 2, 1, 2],
            vec![0, 0, 1, 1, 1, 2, 2],
            vec![4., 1., 8., 5., 2., 9., 6.],
        )
        .to_csr();

        assert_eq!(mat, mat_expected);
    }

    #[test]
    fn test_diags_2() {
        /*
            4     7     0     0     0
            2     5     8     0     0
            0     3     6     9     0
        */

        let diags = array![[1., 2., 3.], [4., 5., 6.], [7., 8., 9.],];

        let shape = (3, 5);

        let mat = sprsext::diags(diags, &[-1, 0, 1], shape);

        let mat_expected = sprs::TriMat::<f64>::from_triplets(
            shape,
            vec![0, 1, 0, 1, 2, 1, 2, 2],
            vec![0, 0, 1, 1, 1, 2, 2, 3],
            vec![4., 2., 7., 5., 3., 8., 6., 9.],
        )
        .to_csr();

        assert_eq!(mat, mat_expected);
    }

    #[test]
    fn test_diags_3() {
        /*
            4     8     0
            1     5     9
            0     2     6
            0     0     3
            0     0     0
        */

        let diags = array![[1., 2., 3.], [4., 5., 6.], [7., 8., 9.],];

        let shape: Shape = (5, 3);

        let mat = sprsext::diags(diags, &[-1, 0, 1], shape);

        let mat_expected = sprs::TriMat::<f64>::from_triplets(
            shape,
            vec![0, 1, 0, 1, 2, 1, 2, 3],
            vec![0, 0, 1, 1, 1, 2, 2, 2],
            vec![4., 1., 8., 5., 2., 9., 6., 3.],
        )
        .to_csr();

        assert_eq!(mat, mat_expected);
    }

    #[test]
    fn test_diags_4() {
        /*
            7     0     0
            4     8     0
            1     5     9
            0     2     6
            0     0     3
        */

        let diags = array![[1., 2., 3.], [4., 5., 6.], [7., 8., 9.],];

        let shape: Shape = (5, 3);

        let mat = sprsext::diags(diags, &[-2, -1, 0], shape);

        let mat_expected = sprs::TriMat::<f64>::from_triplets(
            shape,
            vec![0, 1, 2, 1, 2, 3, 2, 3, 4],
            vec![0, 0, 0, 1, 1, 1, 2, 2, 2],
            vec![7., 4., 1., 8., 5., 2., 9., 6., 3.],
        )
        .to_csr();

        assert_eq!(mat, mat_expected);
    }

    #[test]
    fn test_diags_5() {
        /*
             1     0     0
             0     2     0
             0     0     3
        */

        let shape: Shape = (3, 3);

        let mat = sprsext::diags(array![[1., 2., 3.]], &[0], shape);

        let mat_expected = sprs::TriMat::<f64>::from_triplets(
            shape,
            vec![0, 1, 2],
            vec![0, 1, 2],
            vec![1., 2., 3.],
        )
        .to_csr();

        assert_eq!(mat, mat_expected);
    }

    #[test]
    fn test_diagonal_1() {
        let k = 0;
        let m_csr = sprsext::diags(array![[1., 2., 3.]], &[k], (3, 3));
        let m_csc = m_csr.to_csc();

        assert_eq!(sprsext::diagonal(&m_csr, k), array![1., 2., 3.]);
        assert_eq!(sprsext::diagonal(&m_csc, k), array![1., 2., 3.]);
    }

    #[test]
    fn test_diagonal_2() {
        let k = -1;
        let m_csr = sprsext::diags(array![[1., 2.]], &[k], (3, 3));
        let m_csc = m_csr.to_csc();

        assert_eq!(sprsext::diagonal(&m_csr, k), array![1., 2.]);
        assert_eq!(sprsext::diagonal(&m_csc, k), array![1., 2.]);
    }

    #[test]
    fn test_diagonal_3() {
        let k = 1;
        let m_csr = sprsext::diags(array![[1., 2.]], &[k], (3, 3));
        let m_csc = m_csr.to_csc();

        assert_eq!(sprsext::diagonal(&m_csr, k), array![1., 2.]);
        assert_eq!(sprsext::diagonal(&m_csc, k), array![1., 2.]);
    }

    #[test]
    fn test_diagonal_4() {
        let k = -2;
        let m_csr = sprsext::diags(array![[1., 2., 3.]], &[k], (5, 3));
        let m_csc = m_csr.to_csc();

        assert_eq!(sprsext::diagonal(&m_csr, k), array![1., 2., 3.]);
        assert_eq!(sprsext::diagonal(&m_csc, k), array![1., 2., 3.]);
    }

    #[test]
    fn test_diagonal_5() {
        let k = 1;
        let m_csr = sprsext::diags(array![[1., 2., 3.]], &[k], (3, 5));
        let m_csc = m_csr.to_csc();

        assert_eq!(sprsext::diagonal(&m_csr, k), array![1., 2., 3.]);
        assert_eq!(sprsext::diagonal(&m_csc, k), array![1., 2., 3.]);
    }

    #[test]
    fn test_diagonal_6() {
        let k = -1;
        let m_csr = sprsext::diags(array![[1., 2.]], &[k], (3, 5));
        let m_csc = m_csr.to_csc();

        assert_eq!(sprsext::diagonal(&m_csr, k), array![1., 2.]);
        assert_eq!(sprsext::diagonal(&m_csc, k), array![1., 2.]);
    }
}

// use std::ops::{Mul, Deref};

// impl<'a, I, Iptr, IpStorage, IStorage, DStorage, T> Mul<T> for &'a CsMatBase<T, I, IpStorage, IStorage, DStorage, Iptr> where
//     I: 'a + SpIndex,
//     Iptr: 'a + SpIndex,
//     IpStorage: 'a + Deref<Target = [Iptr]>,
//     IStorage: 'a + Deref<Target = [I]>,
//     DStorage: 'a + Deref<Target = [T]>,
//     T: Real<T> {

//         type Output = CsMatI<f32, I, Iptr>;
//     }
