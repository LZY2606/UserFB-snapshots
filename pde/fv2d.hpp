// Cell-centred finite-volume assembly for -div(k K grad u) = f on the unit square.
// K = diag(kx, ky) (grid-aligned anisotropy), k(x,y) a scalar coefficient field.
// Faces at x=0 and x=1 carry Dirichlet data, faces at y=0 and y=1 are no-flux (Neumann).
#ifndef PDE_FV2D_HPP
#define PDE_FV2D_HPP

#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace pde {

struct problem {
    std::string field = "const"; // const | layers | inclusions
    int    nx = 128, ny = 128;
    double kx = 1.0, ky = 1.0;   // tensor anisotropy
    double contrast = 1.0;       // high/low ratio of the coefficient field
    unsigned seed = 1;
};

inline double hash01(unsigned a, unsigned b, unsigned s) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ (uint64_t(a) * 0xBF58476D1CE4E5B9ull)
               ^ (uint64_t(b) * 0x94D049BB133111EBull) ^ (uint64_t(s) << 32);
    h ^= h >> 31; h *= 0xD6E8FEB86CA77B11ull; h ^= h >> 29;
    return double(h >> 11) / double(1ull << 53);
}

// Coefficient of cell (i,j).
inline double coef(const problem &p, int i, int j) {
    if (p.field == "const") return 1.0;
    double hi = std::sqrt(p.contrast), lo = 1.0 / hi;
    if (p.field == "layers") {
        // horizontal layers of random thickness (1..8 cells at the 64 grid)
        int band = (j * 64) / p.ny;
        return hash01(band, 7, p.seed) < 0.5 ? lo : hi;
    }
    if (p.field == "inclusions") {
        // 16x16 blocks, each block either background or an inclusion
        int bi = (i * 16) / p.nx, bj = (j * 16) / p.ny;
        return hash01(bi, bj, p.seed) < 0.3 ? hi : lo;
    }
    throw std::runtime_error("unknown coefficient field: " + p.field);
}

struct system {
    ptrdiff_t n = 0;
    std::vector<ptrdiff_t> ptr, col;
    std::vector<double> val;
};

// Assemble the operator. Rows are ordered i fastest.
inline system assemble(const problem &p) {
    const int nx = p.nx, ny = p.ny;
    const double hx = 1.0 / nx, hy = 1.0 / ny;
    system S;
    S.n = ptrdiff_t(nx) * ny;
    S.ptr.reserve(S.n + 1);
    S.col.reserve(5 * S.n);
    S.val.reserve(5 * S.n);
    S.ptr.push_back(0);

    auto harm = [](double a, double b) { return 2 * a * b / (a + b); };

    for (int j = 0; j < ny; ++j) {
        for (int i = 0; i < nx; ++i) {
            double kc = coef(p, i, j);
            double tW = 0, tE = 0, tS = 0, tN = 0, diag = 0;
            // west / east
            if (i > 0)  tW = p.kx * harm(kc, coef(p, i-1, j)) / (hx*hx);
            else        diag += 2 * p.kx * kc / (hx*hx); // Dirichlet face, half cell
            if (i < nx-1) tE = p.kx * harm(kc, coef(p, i+1, j)) / (hx*hx);
            else          diag += 2 * p.kx * kc / (hx*hx);
            // south / north: no-flux faces contribute nothing
            if (j > 0)    tS = p.ky * harm(kc, coef(p, i, j-1)) / (hy*hy);
            if (j < ny-1) tN = p.ky * harm(kc, coef(p, i, j+1)) / (hy*hy);
            diag += tW + tE + tS + tN;

            ptrdiff_t r = ptrdiff_t(j) * nx + i;
            if (j > 0)    { S.col.push_back(r - nx); S.val.push_back(-tS); }
            if (i > 0)    { S.col.push_back(r - 1);  S.val.push_back(-tW); }
            S.col.push_back(r); S.val.push_back(diag);
            if (i < nx-1) { S.col.push_back(r + 1);  S.val.push_back(-tE); }
            if (j < ny-1) { S.col.push_back(r + nx); S.val.push_back(-tN); }
            S.ptr.push_back(S.col.size());
        }
    }
    return S;
}

// Smooth manufactured discrete solution; the right-hand side is A*u so the
// discrete solution is known exactly.
inline std::vector<double> manufactured(const problem &p) {
    std::vector<double> u(size_t(p.nx) * p.ny);
    for (int j = 0; j < p.ny; ++j)
        for (int i = 0; i < p.nx; ++i) {
            double x = (i + 0.5) / p.nx, y = (j + 0.5) / p.ny;
            u[size_t(j) * p.nx + i] = 1 + x + std::sin(3.1 * x) * std::cos(2.3 * y) + 0.25 * std::cos(7 * x * y);
        }
    return u;
}

inline std::vector<double> spmv(const system &S, const std::vector<double> &x) {
    std::vector<double> y(S.n, 0.0);
    for (ptrdiff_t i = 0; i < S.n; ++i) {
        double s = 0;
        for (ptrdiff_t k = S.ptr[i]; k < S.ptr[i+1]; ++k) s += S.val[k] * x[S.col[k]];
        y[i] = s;
    }
    return y;
}

} // namespace pde
#endif
