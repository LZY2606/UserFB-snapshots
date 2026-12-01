#include "layer-operator.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <vector>

#include "../common/constants.hpp"

namespace
{
    using DMatrix = std::vector<std::vector<double>>;

    DMatrix makeMatrix(size_t n)
    {
        return DMatrix(n, std::vector<double>(n, 0.0));
    }

    DMatrix multiply(const DMatrix& A, const DMatrix& B)
    {
        const size_t n = A.size();
        DMatrix C = makeMatrix(n);
        for (size_t i = 0; i < n; ++i)
        {
            for (size_t k = 0; k < n; ++k)
            {
                if (A[i][k] == 0.0) continue;
                for (size_t j = 0; j < n; ++j)
                {
                    C[i][j] += A[i][k] * B[k][j];
                }
            }
        }
        return C;
    }

    DMatrix identity(size_t n)
    {
        DMatrix I = makeMatrix(n);
        for (size_t i = 0; i < n; ++i) I[i][i] = 1.0;
        return I;
    }

    DMatrix subtract(const DMatrix& A, const DMatrix& B)
    {
        const size_t n = A.size();
        DMatrix C = makeMatrix(n);
        for (size_t i = 0; i < n; ++i)
        {
            for (size_t j = 0; j < n; ++j)
            {
                C[i][j] = A[i][j] - B[i][j];
            }
        }
        return C;
    }

    double infinityNorm(const DMatrix& A)
    {
        double norm = 0.0;
        for (const auto& row : A)
        {
            double sum = 0.0;
            for (double v : row) sum += std::abs(v);
            norm = std::max(norm, sum);
        }
        return norm;
    }

    // Gauss-Jordan inverse with partial pivoting.
    DMatrix inverse(const DMatrix& A)
    {
        const size_t n = A.size();
        DMatrix M = A;
        DMatrix Inv = identity(n);
        for (size_t col = 0; col < n; ++col)
        {
            size_t pivot = col;
            double pivot_abs = std::abs(M[col][col]);
            for (size_t row = col + 1; row < n; ++row)
            {
                double v = std::abs(M[row][col]);
                if (v > pivot_abs)
                {
                    pivot_abs = v;
                    pivot = row;
                }
            }
            if (pivot_abs < 1e-300)
            {
                throw std::runtime_error("Singular layer operator.");
            }
            if (pivot != col)
            {
                std::swap(M[pivot], M[col]);
                std::swap(Inv[pivot], Inv[col]);
            }

            double divisor = M[col][col];
            for (size_t j = 0; j < n; ++j)
            {
                M[col][j] /= divisor;
                Inv[col][j] /= divisor;
            }
            for (size_t row = 0; row < n; ++row)
            {
                if (row == col) continue;
                double factor = M[row][col];
                if (factor == 0.0) continue;
                for (size_t j = 0; j < n; ++j)
                {
                    M[row][j] -= factor * M[col][j];
                    Inv[row][j] -= factor * Inv[col][j];
                }
            }
        }
        return Inv;
    }

    // Solves A X = B for one or more right hand sides (overwrites B).
    void solveLinear(DMatrix A, DMatrix& B)
    {
        const size_t n = A.size();
        const size_t rhs = B[0].size();
        for (size_t col = 0; col < n; ++col)
        {
            size_t pivot = col;
            double pivot_abs = std::abs(A[col][col]);
            for (size_t row = col + 1; row < n; ++row)
            {
                double v = std::abs(A[row][col]);
                if (v > pivot_abs)
                {
                    pivot_abs = v;
                    pivot = row;
                }
            }
            if (pivot_abs < 1e-300)
            {
                throw std::runtime_error("Singular layer operator.");
            }
            if (pivot != col)
            {
                std::swap(A[pivot], A[col]);
                std::swap(B[pivot], B[col]);
            }
            for (size_t row = 0; row < n; ++row)
            {
                if (row == col) continue;
                double factor = A[row][col] / A[col][col];
                if (factor == 0.0) continue;
                for (size_t k = col + 1; k < n; ++k)
                {
                    A[row][k] -= factor * A[col][k];
                }
                for (size_t k = 0; k < rhs; ++k)
                {
                    B[row][k] -= factor * B[col][k];
                }
            }
        }
        for (size_t i = 0; i < n; ++i)
        {
            double d = A[i][i];
            for (size_t k = 0; k < rhs; ++k) B[i][k] /= d;
        }
    }

    // Scaling-and-squaring matrix exponential with a degree-9 diagonal Pade
    // approximant. Valid for arbitrary real matrices and stays accurate when
    // the argument is large, since the scaled argument is kept small.
    DMatrix matrixExponential(const DMatrix& A, double tau)
    {
        constexpr size_t p = 9;

        size_t squarings = 0;
        double scaled_tau = tau;
        while (infinityNorm(A) * std::abs(scaled_tau) > 0.25)
        {
            scaled_tau *= 0.5;
            ++squarings;
        }

        const size_t n = A.size();
        DMatrix Z = makeMatrix(n);
        for (size_t i = 0; i < n; ++i)
        {
            for (size_t j = 0; j < n; ++j)
            {
                Z[i][j] = A[i][j] * scaled_tau;
            }
        }

        // Pade coefficients c_k = (2p-k)! p! / ((2p)! k! (p-k)!),
        // generated recursively from c_0 = 1.
        std::vector<double> c(p + 1);
        c[0] = 1.0;
        for (size_t k = 0; k < p; ++k)
        {
            c[k + 1] = c[k] * static_cast<double>(p - k) /
                       (static_cast<double>(2 * p - k) * static_cast<double>(k + 1));
        }

        // N(Z) = sum c_k Z^k, D(Z) = sum c_k (-Z)^k, evaluated by Horner.
        DMatrix N = makeMatrix(n), D = makeMatrix(n);
        DMatrix Zpower = identity(n);
        for (size_t k = 0; k <= p; ++k)
        {
            double sign = (k % 2 == 0) ? 1.0 : -1.0;
            for (size_t i = 0; i < n; ++i)
            {
                for (size_t j = 0; j < n; ++j)
                {
                    N[i][j] += c[k] * Zpower[i][j];
                    D[i][j] += sign * c[k] * Zpower[i][j];
                }
            }
            if (k != p) Zpower = multiply(Zpower, Z);
        }

        // R(Z) = D(Z)^-1 N(Z).
        solveLinear(D, N);
        DMatrix result = N;

        for (size_t s = 0; s < squarings; ++s)
        {
            result = multiply(result, result);
        }
        return result;
    }

    DMatrix extractChannel(const LayerOp::Operator& op, bool reflection, int channel)
    {
        const size_t n = op.size();
        DMatrix M = makeMatrix(n);
        for (size_t i = 0; i < n; ++i)
        {
            for (size_t j = 0; j < n; ++j)
            {
                M[i][j] = reflection ? op.R(i, j)[channel] : op.T(i, j)[channel];
            }
        }
        return M;
    }

    void assignChannel(LayerOp::Operator& op, bool reflection, int channel, const DMatrix& M)
    {
        const size_t n = op.size();
        for (size_t i = 0; i < n; ++i)
        {
            for (size_t j = 0; j < n; ++j)
            {
                double v = M[i][j];
                // Remove signed round-off around exact zeros.
                if (std::abs(v) < 1e-14) v = 0.0;
                if (reflection) op.R(i, j)[channel] = v;
                else op.T(i, j)[channel] = v;
            }
        }
    }

    // Scalar (single channel) adding-doubling combination. top is on the
    // eye side of bottom. All internal round trips are summed geometrically.
    void combineScalar(const DMatrix& R1, const DMatrix& T1,
                       const DMatrix& R2, const DMatrix& T2,
                       DMatrix& R, DMatrix& T)
    {
        const size_t n = R1.size();
        DMatrix G = inverse(subtract(identity(n), multiply(R1, R2)));
        DMatrix G_T1 = multiply(G, T1);
        DMatrix R2_G_T1 = multiply(R2, G_T1);
        DMatrix T2_G = multiply(T2, G);

        R = makeMatrix(n);
        T = makeMatrix(n);
        for (size_t i = 0; i < n; ++i)
        {
            for (size_t j = 0; j < n; ++j)
            {
                double r = R1[i][j];
                double t = 0.0;
                for (size_t k = 0; k < n; ++k)
                {
                    r += T1[i][k] * R2_G_T1[k][j];
                    t += T2_G[i][k] * T1[k][j];
                }
                R[i][j] = r;
                T[i][j] = t;
            }
        }
    }

    // Exact slab operator for one channel. The ordinate coefficient matrix
    // is exponentiated for a thin base slab and invariant embedding gives
    // its reflection/transmission, after which doubling reaches the full
    // optical thickness.
    void slabScalar(double tau, double albedo, const LayerOp::Quadrature& quad,
                    DMatrix& R_out, DMatrix& T_out)
    {
        const size_t N = quad.N;
        const size_t M = 2 * N;
        const double c = albedo / (2.0 * static_cast<double>(N));

        // dL/dtau = A L, unknowns ordered [L_up_0..N-1, L_down_0..N-1].
        // Signed ordinates: mu_up = -mu_j, mu_down = +mu_j (tau points inward).
        DMatrix A = makeMatrix(M);
        for (size_t i = 0; i < N; ++i)
        {
            double inv_mu = 1.0 / quad.mu[i];
            for (size_t j = 0; j < N; ++j)
            {
                A[i][j]         = -c * inv_mu; // up row, up_j
                A[i][N + j]     = -c * inv_mu; // up row, down_j
                A[N + i][j]     =  c * inv_mu; // down row, up_j
                A[N + i][N + j] =  c * inv_mu; // down row, down_j
            }
            A[i][i] += inv_mu;
            A[N + i][N + i] -= inv_mu;
        }

        size_t doublings = 0;
        double thin_tau = tau;
        while (thin_tau > 0.125)
        {
            thin_tau *= 0.5;
            ++doublings;
        }

        DMatrix Phi = matrixExponential(A, thin_tau);

        DMatrix Phi_uu = makeMatrix(N), Phi_ud = makeMatrix(N);
        DMatrix Phi_du = makeMatrix(N), Phi_dd = makeMatrix(N);
        for (size_t i = 0; i < N; ++i)
        {
            for (size_t j = 0; j < N; ++j)
            {
                Phi_uu[i][j] = Phi[i][j];
                Phi_ud[i][j] = Phi[i][N + j];
                Phi_du[i][j] = Phi[N + i][j];
                Phi_dd[i][j] = Phi[N + i][N + j];
            }
        }

        // Invariant embedding: L_down(0) = I, L_up(tau) = 0.
        DMatrix R;
        {
            DMatrix rhs = Phi_ud;
            for (auto& row : rhs) for (double& v : row) v = -v;
            solveLinear(Phi_uu, rhs); // -Phi_uu^-1 Phi_ud
            R = rhs;
        }
        DMatrix T;
        {
            DMatrix term = multiply(Phi_du, R);
            T = makeMatrix(N);
            for (size_t i = 0; i < N; ++i)
            {
                for (size_t j = 0; j < N; ++j)
                {
                    T[i][j] = Phi_dd[i][j] + term[i][j];
                }
            }
        }

        for (size_t k = 0; k < doublings; ++k)
        {
            DMatrix R2, T2;
            combineScalar(R, T, R, T, R2, T2);
            R = std::move(R2);
            T = std::move(T2);
        }

        R_out = std::move(R);
        T_out = std::move(T);
    }
}

namespace LayerOp
{
    Quadrature::Quadrature(size_t N) : N(N), mu(N), Q(N)
    {
        const double dOmega = C::TWO_PI / static_cast<double>(N);
        for (size_t j = 0; j < N; ++j)
        {
            mu[j] = (static_cast<double>(j) + 0.5) / static_cast<double>(N);
            Q[j] = mu[j] * dOmega;
        }
    }

    Operator::Operator(size_t N) : N(N), R_(N * N), T_(N * N) { }

    Operator substrateOperator(const glm::dvec3& substrate, const Quadrature& quad)
    {
        const size_t N = quad.N;
        Operator op(N);
        for (size_t i = 0; i < N; ++i)
        {
            for (size_t j = 0; j < N; ++j)
            {
                // Upwelling radiance = (substrate / pi) times the projected
                // integral of the downward radiance.
                op.R(i, j) = substrate * (quad.Q[j] / C::PI);
            }
        }
        return op;
    }

    Operator slabOperator(const OpticalLayer& layer, const Quadrature& quad)
    {
        const size_t N = quad.N;
        Operator result(N);
        for (int channel = 0; channel < 3; ++channel)
        {
            DMatrix R, T;
            slabScalar(layer.tau, layer.albedo[channel], quad, R, T);
            assignChannel(result, true, channel, R);
            assignChannel(result, false, channel, T);
        }
        return result;
    }

    Operator combine(const Operator& top, const Operator& bottom)
    {
        const size_t N = top.size();
        if (bottom.size() != N)
        {
            throw std::runtime_error("Incompatible layer operator quadratures.");
        }
        Operator out(N);
        for (int channel = 0; channel < 3; ++channel)
        {
            DMatrix R1 = extractChannel(top, true, channel);
            DMatrix T1 = extractChannel(top, false, channel);
            DMatrix R2 = extractChannel(bottom, true, channel);
            DMatrix T2 = extractChannel(bottom, false, channel);

            DMatrix R, T;
            combineScalar(R1, T1, R2, T2, R, T);
            assignChannel(out, true, channel, R);
            assignChannel(out, false, channel, T);
        }
        return out;
    }

    Operator solveStack(const std::vector<OpticalLayer>& layers,
                        const glm::dvec3& substrate, const Quadrature& quad)
    {
        Operator stack = substrateOperator(substrate, quad);
        for (auto it = layers.rbegin(); it != layers.rend(); ++it)
        {
            stack = combine(slabOperator(*it, quad), stack);
        }
        return stack;
    }
}
