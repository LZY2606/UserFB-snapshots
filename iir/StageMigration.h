/**
 *
 * "A Collection of Useful C++ Classes for Digital Signal Processing"
 * By Vinnie Falco and Bernd Porr
 *
 * Official project location:
 * https://github.com/berndporr/iir1
 *
 * -----------------------------------------------------------------
 *
 * License: MIT License (http://www.opensource.org/licenses/mit-license.php)
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 **/

#pragma once

#include "Common.h"
#include "Biquad.h"
#include "State.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace Iir {
namespace Custom {
namespace Migration {

/**
 * State relocation between two SOS orderings.
 *
 * The cascade is asked to keep producing the same zero-input response
 * (ZIR) after its sections have been permuted.  With transposed Direct
 * Form II every section contributes two real recursion states, so the
 * requirement becomes a linear system:
 *
 *     A * x_new = z_old
 *
 * where z_old holds R samples of the old order's zero-input output and
 * each row of A maps the new order's initial states to one sample of
 * the new order's zero-input output.  The system can be rank deficient
 * (for example when a pure gain section and an FIR section exchange
 * places), in which case the minimum 2-norm solution is returned.
 *
 * The constraints are built from coefficient copies on the control side;
 * the live processing path only receives the relocated delay lines.  No
 * past input samples are needed.
 **/

namespace detail {

inline bool finiteValue (double v)
{
	return std::isfinite (v);
}

/**
 * Column-pivoted modified Gram-Schmidt QR, rank revealing.
 *
 * On entry A holds an m x n matrix.  The decomposition is
 *
 *     A * P = Q * R
 *
 * with Q holding r orthonormal m-vectors and R an r x n matrix of full
 * row rank in pivoted column space.  Pivots stop once the largest
 * remaining column norm falls below tol relative to the largest
 * initial column norm.
 **/
struct PivotedQR
{
	int rank = 0;
	std::vector<std::vector<double> > q; // m x rank, orthonormal columns
	std::vector<std::vector<double> > r; // rank x n, pivoted space
	std::vector<int> pivot;              // pivot[k] = original column index
	double pivotTolerance = 0.0;
};

inline PivotedQR columnPivotedQR (std::vector<std::vector<double> > a,
                                  const double tolerance)
{
	PivotedQR result;
	const int m = static_cast<int> (a.size ());
	const int n = m ? static_cast<int> (a[0].size ()) : 0;
	result.pivot.resize (n);
	for (int j = 0; j < n; ++j)
		result.pivot[j] = j;
	if (m == 0 || n == 0)
		return result;

	std::vector<double> colNorm (n, 0.0);
	double maxInitialNorm = 0.0;
	for (int j = 0; j < n; ++j)
	{
		double acc = 0.0;
		for (int i = 0; i < m; ++i)
			acc += a[i][j] * a[i][j];
		colNorm[j] = std::sqrt (acc);
		if (colNorm[j] > maxInitialNorm)
			maxInitialNorm = colNorm[j];
	}
	if (!finiteValue (maxInitialNorm) || maxInitialNorm == 0.0)
		return result;
	const double threshold = tolerance * maxInitialNorm;
	result.pivotTolerance = threshold;

	for (int k = 0; k < n; ++k)
	{
		int best = k;
		for (int j = k + 1; j < n; ++j)
			if (colNorm[j] > colNorm[best])
				best = j;
		if (!(colNorm[best] > threshold))
			break;
		if (best != k)
		{
			for (int i = 0; i < m; ++i)
				std::swap (a[i][k], a[i][best]);
			std::swap (colNorm[k], colNorm[best]);
			std::swap (result.pivot[k], result.pivot[best]);
		}

		const double diag = colNorm[k];
		std::vector<double> qk (m, 0.0);
		for (int i = 0; i < m; ++i)
			qk[i] = a[i][k] / diag;

		std::vector<double> row (n, 0.0);
		row[k] = diag;
		for (int j = k + 1; j < n; ++j)
		{
			double dot = 0.0;
			for (int i = 0; i < m; ++i)
				dot += qk[i] * a[i][j];
			// One reorthogonalisation pass keeps the columns of Q
			// mutually orthonormal even for tightly clustered modes.
			double dot2 = 0.0;
			for (int i = 0; i < m; ++i)
			{
				a[i][j] -= dot * qk[i];
				dot2 += qk[i] * a[i][j];
			}
			dot += dot2;
			double residualSq = 0.0;
			for (int i = 0; i < m; ++i)
			{
				a[i][j] -= dot2 * qk[i];
				residualSq += a[i][j] * a[i][j];
			}
			row[j] = dot;
			colNorm[j] = std::sqrt (residualSq);
		}
		result.q.push_back (qk);
		result.r.push_back (row);
		++result.rank;
	}
	return result;
}

/**
 * Minimum 2-norm least squares solution of A x = g.
 *
 * With the rank-revealing decomposition A P = Q R (R full row rank),
 * the minimum-norm solution in pivoted space z is R^T u where u solves
 * R R^T u = Q^T g.  The permutation is then inverted into x.
 **/
struct MinNormResult
{
	bool ok = false;
	int rank = 0;
	double residualNorm = 0.0;
	std::vector<double> x;
};

inline MinNormResult minimumNormSolve (
    const std::vector<std::vector<double> >& a,
    const std::vector<double>& g,
    const double tolerance)
{
	MinNormResult outcome;
	const int m = static_cast<int> (a.size ());
	const int n = m ? static_cast<int> (a[0].size ()) : 0;
	if (m == 0 || n == 0 || static_cast<int> (g.size ()) != m)
		return outcome;
	for (int i = 0; i < m; ++i)
		if (!finiteValue (g[i]))
			return outcome;

	const PivotedQR qr = columnPivotedQR (a, tolerance);
	outcome.rank = qr.rank;
	if (qr.rank == 0)
	{
		// No observable state direction: the minimum-norm feasible
		// vector is the zero vector, accepted only if g is (near) zero.
		double gNorm = 0.0;
		for (double v : g)
			gNorm += v * v;
		outcome.residualNorm = std::sqrt (gNorm);
		outcome.x.assign (n, 0.0);
		outcome.ok = outcome.residualNorm <= 1e-11;
		return outcome;
	}

	const int r = qr.rank;
	// y = Q^T g
	std::vector<double> y (r, 0.0);
	for (int k = 0; k < r; ++k)
	{
		double acc = 0.0;
		for (int i = 0; i < m; ++i)
			acc += qr.q[k][i] * g[i];
		y[k] = acc;
	}
	// Normal matrix M = R R^T with partial-pivot Gaussian elimination.
	std::vector<std::vector<double> > mat (r, std::vector<double> (r + 1, 0.0));
	for (int i = 0; i < r; ++i)
	{
		for (int j = 0; j < r; ++j)
		{
			double acc = 0.0;
			for (int k = 0; k < n; ++k)
				acc += qr.r[i][k] * qr.r[j][k];
			mat[i][j] = acc;
		}
		mat[i][r] = y[i];
	}
	std::vector<int> pivotRow (r);
	for (int k = 0; k < r; ++k)
	{
		int best = k;
		for (int i = k + 1; i < r; ++i)
			if (std::abs (mat[i][k]) > std::abs (mat[best][k]))
				best = i;
		if (!(std::abs (mat[best][k]) > 0.0))
			return outcome; // singular despite rank promise
		std::swap (mat[best], mat[k]);
		pivotRow[k] = best;
		for (int i = k + 1; i < r; ++i)
		{
			const double f = mat[i][k] / mat[k][k];
			for (int j = k; j <= r; ++j)
				mat[i][j] -= f * mat[k][j];
		}
	}
	std::vector<double> u (r, 0.0);
	for (int i = r - 1; i >= 0; --i)
	{
		double acc = mat[i][r];
		for (int j = i + 1; j < r; ++j)
			acc -= mat[i][j] * u[j];
		u[i] = acc / mat[i][i];
	}
	// z = R^T u in pivoted column space, then undo the permutation.
	std::vector<double> z (n, 0.0);
	for (int k = 0; k < n; ++k)
	{
		double acc = 0.0;
		for (int i = 0; i < r; ++i)
			acc += qr.r[i][k] * u[i];
		z[k] = acc;
	}
	outcome.x.assign (n, 0.0);
	for (int k = 0; k < n; ++k)
		outcome.x[qr.pivot[k]] = z[k];
	for (double v : outcome.x)
		if (!finiteValue (v))
			return outcome;

	double residualSq = 0.0;
	double targetSq = 0.0;
	for (int i = 0; i < m; ++i)
	{
		double fitted = 0.0;
		for (int j = 0; j < n; ++j)
			fitted += a[i][j] * outcome.x[j];
		const double e = fitted - g[i];
		residualSq += e * e;
		targetSq += g[i] * g[i];
	}
	outcome.residualNorm = std::sqrt (residualSq);
	const double targetNorm = std::sqrt (targetSq);
	outcome.ok = outcome.residualNorm
	             <= 1e-10 * targetNorm + 1e-11;
	return outcome;
}

/**
 * One transposed Direct Form II zero-input step shared by the target
 * and constraint builders.  Given the current recursion states
 * (s1, s2), section coefficients and the affine input coefficients,
 * the output and next states are linear in the state vector:
 *
 *   out = s1 + b0*in
 *   s1' = s2 - a1*out
 *   s2' =     - a2*out
 **/
inline void tdf2ZeroInputStep (const Biquad& stage,
                               const std::vector<double>& inVec,
                               const std::vector<double>& s1Vec,
                               const std::vector<double>& s2Vec,
                               std::vector<double>& outVec,
                               std::vector<double>& nextS1,
                               std::vector<double>& nextS2)
{
	const int n = static_cast<int> (s1Vec.size ());
	outVec.resize (n);
	nextS1.resize (n);
	nextS2.resize (n);
	for (int k = 0; k < n; ++k)
	{
		const double out = s1Vec[k] + stage.m_b0 * inVec[k];
		outVec[k] = out;
		nextS1[k] = s2Vec[k] - stage.m_a1 * out;
		nextS2[k] = -stage.m_a2 * out;
	}
}

} // namespace detail

/**
 * Outcome of a transposed Direct Form II state migration.
 **/
template <std::size_t NSOS>
struct Tdf2MigrationOutcome
{
	bool success = false;
	int rank = 0;
	double residualNorm = 0.0;
	/** Committed delay lines, indexed by the new section order. */
	std::array<std::array<double, 2>, NSOS> delays{};
};

/**
 * Computes delay lines for a permuted cascade so that its zero-input
 * response equals that of the running cascade.  Coefficients and live
 * states are passed by value-style copies; nothing here mutates the
 * processing object.  The minimum 2-norm solution is chosen whenever
 * the constraints are rank deficient.
 *
 * \param oldStages Normalised section coefficients in the running order.
 * \param oldStates Recursion states (s1, s2 per section) at the block
 *                  boundary, in the running order.
 * \param newOrder  newOrder[i] is the old index of the section that
 *                  occupies position i after the reordering.
 **/
template <std::size_t NSOS>
Tdf2MigrationOutcome<NSOS> computeTdf2Migration (
    const std::array<Biquad, NSOS>& oldStages,
    const std::array<std::array<double, 2>, NSOS>& oldStates,
    const std::array<int, NSOS>& newOrder)
{
	Tdf2MigrationOutcome<NSOS> outcome;
	const int n = static_cast<int> (2 * NSOS);

	// Reorder the normalised coefficient sets without touching any of
	// their values.
	std::array<Biquad, NSOS> newStages;
	for (std::size_t i = 0; i < NSOS; ++i)
		newStages[i] = oldStages[static_cast<std::size_t> (newOrder[i])];

	// R zero-input output samples are enough to observe every mode of
	// an order-2*NSOS cascade; a few extra rows guard numerical slack.
	const int rows = static_cast<int> (2 * NSOS) + 4;

	// Control-side target: scalar ZIR of the running cascade.
	std::array<std::array<double, 2>, NSOS> sim = oldStates;
	std::vector<double> target (rows, 0.0);
	for (int t = 0; t < rows; ++t)
	{
		double signal = 0.0;
		for (std::size_t i = 0; i < NSOS; ++i)
		{
			const double s1 = sim[i][0];
			const double s2 = sim[i][1];
			const double out = s1 + oldStages[i].m_b0 * signal;
			sim[i][0] = s2 - oldStages[i].m_a1 * out;
			sim[i][1] = -oldStages[i].m_a2 * out;
			signal = out;
		}
		target[t] = signal;
		if (!detail::finiteValue (signal))
			return outcome;
	}

	// Constraint matrix: row t maps the new order's initial state
	// vector to zero-input output sample t.  All signals are
	// homogeneous linear combinations, so constants are not needed.
	std::vector<std::vector<double> > matrix (
	    rows, std::vector<double> (n, 0.0));
	std::vector<std::vector<double> > s1 (NSOS, std::vector<double> (n, 0.0));
	std::vector<std::vector<double> > s2 (NSOS, std::vector<double> (n, 0.0));
	for (std::size_t i = 0; i < NSOS; ++i)
	{
		s1[i][2 * i] = 1.0;
		s2[i][2 * i + 1] = 1.0;
	}
	const std::vector<double> zeroInput (n, 0.0);
	for (int t = 0; t < rows; ++t)
	{
		std::vector<double> signal = zeroInput;
		for (std::size_t i = 0; i < NSOS; ++i)
		{
			std::vector<double> outVec, nextS1, nextS2;
			detail::tdf2ZeroInputStep (newStages[i], signal, s1[i], s2[i],
			                           outVec, nextS1, nextS2);
			s1[i] = nextS1;
			s2[i] = nextS2;
			signal = outVec;
		}
		matrix[t] = signal;
		for (double v : signal)
			if (!detail::finiteValue (v))
				return outcome;
	}

	const detail::MinNormResult solved =
	    detail::minimumNormSolve (matrix, target, 1e-11);
	if (!solved.ok || static_cast<int> (solved.x.size ()) != n)
		return outcome;

	for (std::size_t i = 0; i < NSOS; ++i)
	{
		outcome.delays[i][0] = solved.x[2 * i];
		outcome.delays[i][1] = solved.x[2 * i + 1];
	}
	outcome.rank = solved.rank;
	outcome.residualNorm = solved.residualNorm;
	outcome.success = true;
	return outcome;
}

} // namespace Migration
} // namespace Custom
} // namespace Iir
