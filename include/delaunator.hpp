#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iostream>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

namespace delaunator {

//@see https://stackoverflow.com/questions/33333363/built-in-mod-vs-custom-mod-function-improve-the-performance-of-modulus-op/33333636#33333636
inline size_t fast_mod(const size_t i, const size_t c) {
    return i >= c ? i % c : i;
}

// Kahan and Babuska summation, Neumaier variant; accumulates less FP error
inline double sum(const std::vector<double>& x) {
    double sum = x[0];
    double err = 0.0;

    for (size_t i = 1; i < x.size(); i++) {
        const double k = x[i];
        const double m = sum + k;
        err += std::fabs(sum) >= std::fabs(k) ? sum - m + k : k - m + sum;
        sum = m;
    }
    return sum + err;
}

inline double dist(
    const double ax,
    const double ay,
    const double bx,
    const double by) {
    const double dx = ax - bx;
    const double dy = ay - by;
    return dx * dx + dy * dy;
}

inline double circumradius(
    const double ax,
    const double ay,
    const double bx,
    const double by,
    const double cx,
    const double cy) {
    const double dx = bx - ax;
    const double dy = by - ay;
    const double ex = cx - ax;
    const double ey = cy - ay;

    const double bl = dx * dx + dy * dy;
    const double cl = ex * ex + ey * ey;
    const double d = dx * ey - dy * ex;

    const double x = (ey * bl - dy * cl) * 0.5 / d;
    const double y = (dx * cl - ex * bl) * 0.5 / d;

    if ((bl > 0.0 || bl < 0.0) && (cl > 0.0 || cl < 0.0) && (d > 0.0 || d < 0.0)) {
        return x * x + y * y;
    } else {
        return std::numeric_limits<double>::max();
    }
}

inline bool orient(
    const double px,
    const double py,
    const double qx,
    const double qy,
    const double rx,
    const double ry) {
    return (qy - py) * (rx - qx) - (qx - px) * (ry - qy) < 0.0;
}

inline std::pair<double, double> circumcenter(
    const double ax,
    const double ay,
    const double bx,
    const double by,
    const double cx,
    const double cy) {
    const double dx = bx - ax;
    const double dy = by - ay;
    const double ex = cx - ax;
    const double ey = cy - ay;

    const double bl = dx * dx + dy * dy;
    const double cl = ex * ex + ey * ey;
    const double d = dx * ey - dy * ex;

    const double x = ax + (ey * bl - dy * cl) * 0.5 / d;
    const double y = ay + (dx * cl - ex * bl) * 0.5 / d;

    return std::make_pair(x, y);
}

struct compare {

    std::vector<double> const& coords;
    double cx;
    double cy;

    bool operator()(std::size_t i, std::size_t j) {
        const double d1 = dist(coords[2 * i], coords[2 * i + 1], cx, cy);
        const double d2 = dist(coords[2 * j], coords[2 * j + 1], cx, cy);
        const double diff1 = d1 - d2;
        const double diff2 = coords[2 * i] - coords[2 * j];
        const double diff3 = coords[2 * i + 1] - coords[2 * j + 1];

        if (diff1 > 0.0 || diff1 < 0.0) {
            return diff1 < 0;
        } else if (diff2 > 0.0 || diff2 < 0.0) {
            return diff2 < 0;
        } else {
            return diff3 < 0;
        }
    }
};

inline bool in_circle(
    const double ax,
    const double ay,
    const double bx,
    const double by,
    const double cx,
    const double cy,
    const double px,
    const double py) {
    const double dx = ax - px;
    const double dy = ay - py;
    const double ex = bx - px;
    const double ey = by - py;
    const double fx = cx - px;
    const double fy = cy - py;

    const double ap = dx * dx + dy * dy;
    const double bp = ex * ex + ey * ey;
    const double cp = fx * fx + fy * fy;

    return (dx * (ey * cp - bp * fy) -
            dy * (ex * cp - bp * fx) +
            ap * (ex * fy - ey * fx)) < 0.0;
}

// ---------------------------------------------------------------------------
// Exact predicates.
//
// Every input coordinate is a binary64 value, hence an exact rational with a
// power-of-two denominator.  We scale all coordinates by one common power of
// two so they become exact integers (the same idea as scripts/check_mesh.py).
// Orientation then fits in __int128 for survey-scale data; the in-circle
// determinant needs up to ~256 bits, which I256 provides exactly.  For inputs
// whose scale mix would overflow the fixed path, a small dynamic big integer
// (Big) keeps the predicates exact.
// ---------------------------------------------------------------------------
namespace exact {

using i64 = std::int64_t;
using u64 = std::uint64_t;
using i128 = __int128_t;
using u128 = __uint128_t;

// Signed 256-bit integer in two's complement (limb 0 is least significant).
struct I256 {
    u64 d[4];
};

inline int i256_sign(const I256& r) {
    if (r.d[3] & (1ULL << 63)) return -1;
    return (r.d[0] | r.d[1] | r.d[2] | r.d[3]) ? 1 : 0;
}

inline I256 i256_neg(const I256& a) {
    I256 r;
    u64 carry = 1;
    for (int i = 0; i < 4; i++) {
        u128 s = static_cast<u128>(~a.d[i]) + carry;
        r.d[i] = static_cast<u64>(s);
        carry = static_cast<u64>(s >> 64);
    }
    return r;
}

inline I256 i256_add(const I256& a, const I256& b) {
    I256 r;
    u64 carry = 0;
    for (int i = 0; i < 4; i++) {
        u128 s = static_cast<u128>(a.d[i]) + b.d[i] + carry;
        r.d[i] = static_cast<u64>(s);
        carry = static_cast<u64>(s >> 64);
    }
    return r;
}

inline I256 i256_sub(const I256& a, const I256& b) {
    return i256_add(a, i256_neg(b));
}

// Signed comparison of two two's-complement I256 values: -1/0/+1.
inline int i256_cmp(const I256& a, const I256& b) {
    const bool na = (a.d[3] & (1ULL << 63)) != 0;
    const bool nb = (b.d[3] & (1ULL << 63)) != 0;
    if (na != nb) return na ? -1 : 1;
    for (int i = 3; i >= 0; i--) {
        if (a.d[i] != b.d[i]) return a.d[i] < b.d[i] ? -1 : 1;
    }
    return 0;
}

// Unsigned division of a non-negative I256 by a 64-bit divisor.
inline I256 i256_div_small(const I256& a, u64 d) {
    I256 r;
    u64 rem = 0;
    for (int i = 3; i >= 0; i--) {
        const u128 cur = (static_cast<u128>(rem) << 64) | a.d[i];
        r.d[i] = static_cast<u64>(cur / d);
        rem = static_cast<u64>(cur % d);
    }
    return r;
}

// Exact product of two signed 128-bit values into a signed 256-bit value.
// The callers only use this when the magnitudes and the final determinant
// stay inside 256 bits (guaranteed by the fast-path scale check).
inline I256 mul_i128(i128 x, i128 y) {
    const bool nx = x < 0;
    const bool ny = y < 0;
    const u128 ax = nx ? static_cast<u128>(-x) : static_cast<u128>(x);
    const u128 ay = ny ? static_cast<u128>(-y) : static_cast<u128>(y);
    const u64 a0 = static_cast<u64>(ax);
    const u64 a1 = static_cast<u64>(ax >> 64);
    const u64 b0 = static_cast<u64>(ay);
    const u64 b1 = static_cast<u64>(ay >> 64);

    const u128 p00 = static_cast<u128>(a0) * b0;
    const u64 r0 = static_cast<u64>(p00);
    const u64 t0 = static_cast<u64>(p00 >> 64);

    const u128 q1 = static_cast<u128>(a0) * b1;
    const u128 q2 = static_cast<u128>(a1) * b0;
    const u128 mid = q1 + q2 + static_cast<u128>(t0);
    const u64 r1 = static_cast<u64>(mid);
    const u64 mid_hi = static_cast<u64>(mid >> 64);

    const u128 hi = static_cast<u128>(a1) * b1 + mid_hi;
    I256 r;
    r.d[0] = r0;
    r.d[1] = r1;
    r.d[2] = static_cast<u64>(hi);
    r.d[3] = static_cast<u64>(hi >> 64);

    if (nx ^ ny) r = i256_neg(r);
    return r;
}

// Exact mirror of the library's orient() expression for scaled integer coords:
//   E = (Y[q]-Y[p])*(X[r]-X[q]) - (X[q]-X[p])*(Y[r]-Y[q])
// Returns the sign of E (-1/0/+1); the floating routine tests E < 0.
inline int orient_sign_fast(
    const std::vector<i64>& X, const std::vector<i64>& Y,
    std::size_t p, std::size_t q, std::size_t r) {
    const i128 e =
        (static_cast<i128>(Y[q]) - Y[p]) * (static_cast<i128>(X[r]) - X[q]) -
        (static_cast<i128>(X[q]) - X[p]) * (static_cast<i128>(Y[r]) - Y[q]);
    return (e > 0) - (e < 0);
}

inline bool orient_custom_fast(
    const std::vector<i64>& X, const std::vector<i64>& Y,
    std::size_t p, std::size_t q, std::size_t r) {
    return orient_sign_fast(X, Y, p, q, r) < 0;
}

// Exact in-circle test with the same argument/sign convention as in_circle():
// triangle (A,B,C) is the stored (cyclically ordered, clockwise) triangle and
// P is the opposite vertex; returns true when P lies strictly inside its
// circumcircle (the condition that must trigger a flip).
inline bool in_circle_fast(
    const std::vector<i64>& X, const std::vector<i64>& Y,
    std::size_t A, std::size_t B, std::size_t C, std::size_t P) {
    const i128 ax = static_cast<i128>(X[A]) - X[P];
    const i128 ay = static_cast<i128>(Y[A]) - Y[P];
    const i128 bx = static_cast<i128>(X[B]) - X[P];
    const i128 by = static_cast<i128>(Y[B]) - Y[P];
    const i128 cx = static_cast<i128>(X[C]) - X[P];
    const i128 cy = static_cast<i128>(Y[C]) - Y[P];

    const i128 ra = ax * ax + ay * ay;
    const i128 rb = bx * bx + by * by;
    const i128 rc = cx * cx + cy * cy;

    const i128 cbc = bx * cy - by * cx;  // cross(B-P, C-P)
    const i128 cac = ax * cy - ay * cx;  // cross(A-P, C-P)
    const i128 cab = ax * by - ay * bx;  // cross(A-P, B-P)

    const I256 t1 = mul_i128(ra, cbc);
    const I256 t2 = mul_i128(rb, cac);
    const I256 t3 = mul_i128(rc, cab);
    const I256 det = i256_add(i256_add(t1, i256_neg(t2)), t3);
    return i256_sign(det) < 0;
}

// ---------------------------------------------------------------------------
// Minimal signed arbitrary-precision integer, used only for input scales that
// the fixed-width fast path cannot represent.  The hot triangulation never
// reaches it for survey/grid data.
// ---------------------------------------------------------------------------
struct Big {
    bool neg = false;
    std::vector<u64> d;  // magnitude limbs, least significant first, normalized

    Big() : d(1, 0) {}
    explicit Big(u64 v) : d(1, v) { normalize(); }

    void normalize() {
        while (d.size() > 1 && d.back() == 0) d.pop_back();
        if (d.size() == 1 && d[0] == 0) neg = false;
    }
};

inline int big_sign(const Big& a) {
    if (a.d.size() == 1 && a.d[0] == 0) return 0;
    return a.neg ? -1 : 1;
}

inline int big_cmp_mag(const Big& a, const Big& b) {
    if (a.d.size() != b.d.size()) return a.d.size() < b.d.size() ? -1 : 1;
    for (std::size_t i = a.d.size(); i-- > 0;) {
        if (a.d[i] != b.d[i]) return a.d[i] < b.d[i] ? -1 : 1;
    }
    return 0;
}

// Signed comparison of two Big values: -1 if a < b, 0 if equal, 1 if a > b.
inline int big_cmp_signed(const Big& a, const Big& b) {
    const int sa = big_sign(a);
    const int sb = big_sign(b);
    if (sa != sb) return sa < sb ? -1 : 1;  // includes zero vs signed
    if (sa == 0) return 0;
    const int m = big_cmp_mag(a, b);
    return a.neg ? -m : m;
}

inline Big big_add_mag(const Big& a, const Big& b) {
    Big r;
    r.d.clear();
    r.d.resize(std::max(a.d.size(), b.d.size()) + 1, 0);
    u64 carry = 0;
    for (std::size_t i = 0; i < r.d.size(); i++) {
        u64 av = i < a.d.size() ? a.d[i] : 0;
        u64 bv = i < b.d.size() ? b.d[i] : 0;
        u128 s = static_cast<u128>(av) + bv + carry;
        r.d[i] = static_cast<u64>(s);
        carry = static_cast<u64>(s >> 64);
    }
    r.normalize();
    return r;
}

inline Big big_sub_mag(const Big& a, const Big& b) {  // requires |a| >= |b|
    Big r;
    r.d.clear();
    r.d.resize(a.d.size(), 0);
    u64 borrow = 0;
    for (std::size_t i = 0; i < a.d.size(); i++) {
        u64 bv = i < b.d.size() ? b.d[i] : 0;
        u128 s = static_cast<u128>(a.d[i]) - bv - borrow;
        r.d[i] = static_cast<u64>(s);
        borrow = (s >> 64) ? 1 : 0;  // unsigned wrap indicates borrow
    }
    r.normalize();
    return r;
}

inline Big big_add(const Big& a, const Big& b) {
    if (a.neg == b.neg) {
        Big r = big_add_mag(a, b);
        r.neg = a.neg && big_sign(r) != 0;
        return r;
    }
    int c = big_cmp_mag(a, b);
    if (c == 0) return Big();
    if (c > 0) {
        Big r = big_sub_mag(a, b);
        r.neg = a.neg;
        return r;
    }
    Big r = big_sub_mag(b, a);
    r.neg = b.neg;
    return r;
}

inline Big big_sub(const Big& a, const Big& b) {
    Big nb = b;
    if (big_sign(b) != 0) nb.neg = !b.neg;
    return big_add(a, nb);
}

inline Big big_mul(const Big& a, const Big& b) {
    Big r;
    r.d.assign(a.d.size() + b.d.size(), 0);
    for (std::size_t i = 0; i < a.d.size(); i++) {
        u64 carry = 0;
        for (std::size_t j = 0; j < b.d.size(); j++) {
            u128 cur = static_cast<u128>(r.d[i + j]) +
                       static_cast<u128>(a.d[i]) * b.d[j] + carry;
            r.d[i + j] = static_cast<u64>(cur);
            carry = static_cast<u64>(cur >> 64);
        }
        r.d[i + b.d.size()] += carry;
    }
    r.neg = a.neg ^ b.neg;
    r.normalize();
    return r;
}

// value = sign * sig * 2^shift_bits, where sig is the exact binary64
// significand as an integer and shift_bits >= 0.
inline Big big_from_sig(u64 sig, int shift_bits, bool negative) {
    Big r;
    r.d.clear();
    const int limb_shift = shift_bits / 64;
    const int bit_shift = shift_bits % 64;
    r.d.assign(limb_shift + 2, 0);
    if (bit_shift == 0) {
        r.d[limb_shift] = sig;
    } else {
        r.d[limb_shift] = sig << bit_shift;
        r.d[limb_shift + 1] = sig >> (64 - bit_shift);
    }
    r.neg = negative;
    r.normalize();
    return r;
}

inline int orient_sign_big(
    const std::vector<Big>& X, const std::vector<Big>& Y,
    std::size_t p, std::size_t q, std::size_t r) {
    const Big uy = big_sub(Y[q], Y[p]);
    const Big vx = big_sub(X[r], X[q]);
    const Big ux = big_sub(X[q], X[p]);
    const Big vy = big_sub(Y[r], Y[q]);
    const Big e = big_sub(big_mul(uy, vx), big_mul(ux, vy));
    return big_sign(e);
}

inline bool orient_custom_big(
    const std::vector<Big>& X, const std::vector<Big>& Y,
    std::size_t p, std::size_t q, std::size_t r) {
    return orient_sign_big(X, Y, p, q, r) < 0;
}

inline bool in_circle_big(
    const std::vector<Big>& X, const std::vector<Big>& Y,
    std::size_t A, std::size_t B, std::size_t C, std::size_t P) {
    const Big ax = big_sub(X[A], X[P]);
    const Big ay = big_sub(Y[A], Y[P]);
    const Big bx = big_sub(X[B], X[P]);
    const Big by = big_sub(Y[B], Y[P]);
    const Big cx = big_sub(X[C], X[P]);
    const Big cy = big_sub(Y[C], Y[P]);

    const Big ra = big_add(big_mul(ax, ax), big_mul(ay, ay));
    const Big rb = big_add(big_mul(bx, bx), big_mul(by, by));
    const Big rc = big_add(big_mul(cx, cx), big_mul(cy, cy));

    const Big cbc = big_sub(big_mul(bx, cy), big_mul(by, cx));
    const Big cac = big_sub(big_mul(ax, cy), big_mul(ay, cx));
    const Big cab = big_sub(big_mul(ax, by), big_mul(ay, bx));

    const Big det = big_add(
        big_sub(big_mul(ra, cbc), big_mul(rb, cac)),
        big_mul(rc, cab));
    return big_sign(det) < 0;
}

// Extract the exact integer scaling of every binary64 coordinate relative to
// a common power of two.  Returns false (and leaves fast vectors empty) when
// the scaled values do not fit int64; the caller then uses the Big path.
struct ScaledCoords {
    std::vector<i64> x;
    std::vector<i64> y;
    std::vector<Big> bx;
    std::vector<Big> by;
    int scale_k = 0;  // coordinates are exact(v) * 2^scale_k
    bool fast = true;
};

inline void build_big_coords(ScaledCoords& sc, const std::vector<double>& coords) {
    const std::size_t n = coords.size() >> 1;
    // Recover K from the already-scaled fast vectors is not possible in the
    // width-only case, so recompute it here the same way as build_scaled.
    int K = 0;
    for (std::size_t i = 0; i < coords.size(); i++) {
        const double v = coords[i];
        u64 bits;
        std::memcpy(&bits, &v, sizeof(bits));
        const u64 exp_field = (bits >> 52) & 0x7ffULL;
        if (v == 0.0) continue;
        const int q = (exp_field == 0) ? -1074
                                        : static_cast<int>(exp_field) - 1075;
        if (-q > K) K = -q;
    }
    sc.scale_k = K;
    sc.fast = false;
    sc.bx.assign(n, Big());
    sc.by.assign(n, Big());
    for (std::size_t i = 0; i < n; i++) {
        for (int axis = 0; axis < 2; axis++) {
            const double v = coords[2 * i + axis];
            u64 bits;
            std::memcpy(&bits, &v, sizeof(bits));
            const bool negative = (bits >> 63) != 0;
            const u64 exp_field = (bits >> 52) & 0x7ffULL;
            const u64 mant = bits & ((1ULL << 52) - 1);
            u64 sig;
            int q;
            if (v == 0.0) {
                sig = 0;
                q = 0;
            } else if (exp_field == 0) {
                sig = mant;
                q = -1074;
            } else {
                sig = (1ULL << 52) + mant;
                q = static_cast<int>(exp_field) - 1075;
            }
            const Big bv = big_from_sig(sig, q + K, negative && sig != 0);
            if (axis == 0) sc.bx[i] = bv;
            else sc.by[i] = bv;
        }
    }
}

inline ScaledCoords build_scaled(const std::vector<double>& coords) {
    ScaledCoords sc;
    const std::size_t n = coords.size() >> 1;

    // Pass 1: common power-of-two scale K = max denominator exponent.
    int K = 0;
    for (std::size_t i = 0; i < coords.size(); i++) {
        const double v = coords[i];
        u64 bits;
        std::memcpy(&bits, &v, sizeof(bits));
        const u64 exp_field = (bits >> 52) & 0x7ffULL;
        if (v == 0.0) continue;
        int q;  // v = sig * 2^q
        if (exp_field == 0) {
            q = -1074;  // subnormal: v = mant * 2^-1074, sig = mant
        } else {
            q = static_cast<int>(exp_field) - 1075;
        }
        const int need = -q;
        if (need > K) K = need;
    }
    sc.scale_k = K;

    sc.x.resize(n);
    sc.y.resize(n);

    // Pass 2: exact scaled integers X_i = exact(v_i) * 2^K when they fit i64.
    bool overflow = false;
    for (std::size_t i = 0; i < n; i++) {
        for (int axis = 0; axis < 2; axis++) {
            const double v = coords[2 * i + axis];
            u64 bits;
            std::memcpy(&bits, &v, sizeof(bits));
            const bool negative = (bits >> 63) != 0;
            const u64 exp_field = (bits >> 52) & 0x7ffULL;
            const u64 mant = bits & ((1ULL << 52) - 1);

            u64 sig;
            int q;
            if (v == 0.0) {
                sig = 0;
                q = 0;
            } else if (exp_field == 0) {
                sig = mant;
                q = -1074;
            } else {
                sig = (1ULL << 52) + mant;
                q = static_cast<int>(exp_field) - 1075;
            }
            const int e = q + K;  // >= 0

            i64 iv = 0;
            bool fits = (sig == 0);
            if (sig != 0) {
                if (e < 63 && sig < (1ULL << (63 - e))) {
                    const u64 mag = sig << e;
                    iv = negative ? -static_cast<i64>(mag)
                                   : static_cast<i64>(mag);
                    fits = true;
                }
            }
            if (fits) {
                if (axis == 0) sc.x[i] = iv;
                else sc.y[i] = iv;
            } else {
                overflow = true;
            }
        }
    }

    // Pass 3 (cold): scale mixes too wide for i64 -> exact dynamic big ints.
    if (overflow) {
        build_big_coords(sc, coords);
    }
    return sc;
}

// The fixed-width predicates are exact only while coordinate spans keep every
// intermediate inside the checked widths.  Survey/grid data (metres, 0.1 m
// spacing, <= ~2e5 points) is far inside these bounds.
inline bool fast_width_ok(const ScaledCoords& sc) {
    if (!sc.fast) return false;
    i64 minx = sc.x[0], maxx = sc.x[0];
    i64 miny = sc.y[0], maxy = sc.y[0];
    for (std::size_t i = 1; i < sc.x.size(); i++) {
        if (sc.x[i] < minx) minx = sc.x[i];
        if (sc.x[i] > maxx) maxx = sc.x[i];
        if (sc.y[i] < miny) miny = sc.y[i];
        if (sc.y[i] > maxy) maxy = sc.y[i];
    }
    const i128 spanx = static_cast<i128>(maxx) - minx;
    const i128 spany = static_cast<i128>(maxy) - miny;
    // Differences <= 2^62 keep squares/products and the 256-bit determinant safe.
    return spanx <= (static_cast<i128>(1) << 62) &&
           spany <= (static_cast<i128>(1) << 62);
}

// Approximate an unsigned 256-bit magnitude as a double (relative error ~eps).
inline double i256_to_double(const I256& r) {
    double v = 0.0;
    for (int i = 3; i >= 0; i--) {
        v *= 18446744073709551616.0;  // 2^64
        v += static_cast<double>(r.d[i]);
    }
    return v;
}

inline double big_to_double(const Big& a) {
    double v = 0.0;
    for (std::size_t i = a.d.size(); i-- > 0;) {
        v *= 18446744073709551616.0;  // 2^64
        v += static_cast<double>(a.d[i]);
    }
    return a.neg ? -v : v;
}

} // namespace exact

constexpr double EPSILON = std::numeric_limits<double>::epsilon();
constexpr std::size_t INVALID_INDEX = std::numeric_limits<std::size_t>::max();

inline bool check_pts_equal(double x1, double y1, double x2, double y2) {
    return std::fabs(x1 - x2) <= EPSILON &&
           std::fabs(y1 - y2) <= EPSILON;
}

// monotonically increases with real angle, but doesn't need expensive trigonometry
inline double pseudo_angle(const double dx, const double dy) {
    const double p = dx / (std::abs(dx) + std::abs(dy));
    return (dy > 0.0 ? 3.0 - p : 1.0 + p) / 4.0; // [0..1)
}

struct DelaunatorPoint {
    std::size_t i;
    double x;
    double y;
    std::size_t t;
    std::size_t prev;
    std::size_t next;
    bool removed;
};

class Delaunator {

public:
    std::vector<double> const& coords;
    std::vector<std::size_t> triangles;
    std::vector<std::size_t> halfedges;
    std::vector<std::size_t> hull_prev;
    std::vector<std::size_t> hull_next;
    std::vector<std::size_t> hull_tri;
    std::size_t hull_start;

    Delaunator(std::vector<double> const& in_coords);

    double get_hull_area();

private:
    std::vector<std::size_t> m_hash;
    double m_center_x;
    double m_center_y;
    std::size_t m_hash_size;
    std::vector<std::size_t> m_edge_stack;

    // Exact integer-scaled coordinates and the predicate backend.
    exact::ScaledCoords m_scaled;
    bool m_exact_fast;

    std::size_t legalize(std::size_t a);
    std::size_t hash_key(double x, double y) const;
    bool orient_exact(std::size_t p, std::size_t q, std::size_t r) const;
    bool in_circle_exact(
        std::size_t a, std::size_t b, std::size_t c, std::size_t p) const;
    // Return the boundary halfedge slot whose origin is v.  hull_tri[v] is a
    // hint that flips can leave stale under near-degenerate flip sequences;
    // validate it and fall back to an exact scan when necessary.
    std::size_t boundary_halfedge(std::size_t v) const;
    std::size_t add_triangle(
        std::size_t i0,
        std::size_t i1,
        std::size_t i2,
        std::size_t a,
        std::size_t b,
        std::size_t c);
    void link(std::size_t a, std::size_t b);
};

Delaunator::Delaunator(std::vector<double> const& in_coords)
    : coords(in_coords),
      triangles(),
      halfedges(),
      hull_prev(),
      hull_next(),
      hull_tri(),
      hull_start(),
      m_hash(),
      m_center_x(),
      m_center_y(),
      m_hash_size(),
      m_edge_stack(),
      m_scaled(),
      m_exact_fast(true) {
    std::size_t n = coords.size() >> 1;
    if (n == 0) {
        throw std::runtime_error("not triangulation");
    }

    // Exact integer view of the input (binary64 values are exact rationals).
    m_scaled = exact::build_scaled(coords);
    m_exact_fast = exact::fast_width_ok(m_scaled);
    if (!m_exact_fast && m_scaled.bx.empty()) {
        // Coordinates fit i64 but the determinant would exceed I256 width.
        exact::build_big_coords(m_scaled, coords);
    }

    // Degenerate inputs: fewer than three distinct points, or all distinct
    // points exactly collinear.  The historical contract is a runtime_error.
    {
        const std::size_t pa = 0;
        std::size_t pb = INVALID_INDEX;
        auto same_coord = [&](std::size_t a, std::size_t b) -> bool {
            if (m_exact_fast) {
                return m_scaled.x[a] == m_scaled.x[b] &&
                       m_scaled.y[a] == m_scaled.y[b];
            }
            return exact::big_cmp_signed(m_scaled.bx[a], m_scaled.bx[b]) == 0 &&
                   exact::big_cmp_signed(m_scaled.by[a], m_scaled.by[b]) == 0;
        };
        for (std::size_t i = 1; i < n; i++) {
            if (!same_coord(i, pa)) {
                pb = i;
                break;
            }
        }
        if (pb == INVALID_INDEX) {
            throw std::runtime_error("not triangulation");
        }
        bool all_collinear = true;
        for (std::size_t i = 0; i < n; i++) {
            const int s = m_exact_fast
                ? exact::orient_sign_fast(m_scaled.x, m_scaled.y, pa, pb, i)
                : exact::orient_sign_big(m_scaled.bx, m_scaled.by, pa, pb, i);
            if (s != 0) {
                all_collinear = false;
                break;
            }
        }
        if (all_collinear) {
            throw std::runtime_error("not triangulation");
        }
    }

    // ---- insertion order and seed ---------------------------------------
    //
    // Two ordering strategies, both compatible with the incremental hull
    // algorithm and the exact predicates:
    //  * strict radial expansion around a central seed (the classic
    //    delaunator order) for scatter / clusters / grids / transects: the
    //    disk-convexity argument keeps every new point outside the current
    //    hull and the growth stays local;
    //  * lexicographic sweep from a front seed for boundary-dominated sets
    //    (rings, ovals, exact circles): almost every point is a convex-hull
    //    vertex, so a radial key is a noise-dominated tie and the sweep walks
    //    the rim in coherent arc order.
    auto coord_less = [this](std::size_t a, std::size_t b) -> bool {
        int cx, cy;
        if (m_exact_fast) {
            cx = (m_scaled.x[a] > m_scaled.x[b]) - (m_scaled.x[a] < m_scaled.x[b]);
            cy = (m_scaled.y[a] > m_scaled.y[b]) - (m_scaled.y[a] < m_scaled.y[b]);
        } else {
            cx = exact::big_cmp_signed(m_scaled.bx[a], m_scaled.bx[b]);
            cy = exact::big_cmp_signed(m_scaled.by[a], m_scaled.by[b]);
        }
        if (cx != 0) return cx < 0;
        if (cy != 0) return cy < 0;
        return a < b;  // exact duplicate coordinates: stable by input index
    };
    auto coord_eq = [this](std::size_t a, std::size_t b) -> bool {
        if (m_exact_fast) {
            return m_scaled.x[a] == m_scaled.x[b] &&
                   m_scaled.y[a] == m_scaled.y[b];
        }
        return exact::big_cmp_signed(m_scaled.bx[a], m_scaled.bx[b]) == 0 &&
               exact::big_cmp_signed(m_scaled.by[a], m_scaled.by[b]) == 0;
    };

    double dminx = std::numeric_limits<double>::max();
    double dmaxx = -std::numeric_limits<double>::max();
    double dminy = std::numeric_limits<double>::max();
    double dmaxy = -std::numeric_limits<double>::max();
    std::vector<std::size_t> ids;
    ids.reserve(n);
    for (std::size_t i = 0; i < n; i++) {
        const double dx0 = coords[2 * i];
        const double dy0 = coords[2 * i + 1];
        if (dx0 < dminx) dminx = dx0;
        if (dx0 > dmaxx) dmaxx = dx0;
        if (dy0 < dminy) dminy = dy0;
        if (dy0 > dmaxy) dmaxy = dy0;
        ids.push_back(i);
    }
    const double cx = (dminx + dmaxx) * 0.5;
    const double cy = (dminy + dmaxy) * 0.5;

    // Exact deduplication via lexicographic order; ord stays lex-sorted,
    // which is the order required by the linear monotone-chain hull count.
    std::sort(ids.begin(), ids.end(), coord_less);
    std::vector<std::size_t> ord;
    ord.reserve(n);
    for (std::size_t idx : ids) {
        if (ord.empty() || !coord_eq(idx, ord.back())) {
            ord.push_back(idx);
        }
    }
    const std::size_t nd = ord.size();

    // Classify the layout from its exact convex hull (ord is lex sorted):
    //  * boundary-dominated (rings/ovals/circles): most distinct points are
    //    strict hull vertices -> lex sweep around the rim;
    //  * ultra-thin near-collinear strips: hull area is negligible versus the
    //    bounding box -> lex sweep along the line (the central radial seed is
    //    ill-conditioned there);
    //  * everything else (scatter, clusters, regular grids, transects with
    //    off-line benchmarks): classic central-seed radial order.
    bool boundary_dominated = false;
    bool is_thin = false;
    if (m_exact_fast) {
        auto cross_std = [&](std::size_t a, std::size_t b, std::size_t c)
            -> exact::i128 {
            return (static_cast<exact::i128>(m_scaled.x[b]) - m_scaled.x[a]) *
                       (static_cast<exact::i128>(m_scaled.y[c]) - m_scaled.y[a]) -
                   (static_cast<exact::i128>(m_scaled.y[b]) - m_scaled.y[a]) *
                       (static_cast<exact::i128>(m_scaled.x[c]) - m_scaled.x[a]);
        };
        std::vector<std::size_t> lower, upper;
        lower.reserve(nd);
        upper.reserve(nd);
        for (std::size_t idx : ord) {
            while (lower.size() >= 2 &&
                   cross_std(lower[lower.size() - 2], lower.back(), idx) <= 0) {
                lower.pop_back();
            }
            lower.push_back(idx);
        }
        for (std::size_t ki = nd; ki-- > 0;) {
            const std::size_t idx = ord[ki];
            while (upper.size() >= 2 &&
                   cross_std(upper[upper.size() - 2], upper.back(), idx) <= 0) {
                upper.pop_back();
            }
            upper.push_back(idx);
        }
        // Clean cyclic hull: lower left->right without its last point, then
        // upper right->left without its last point.
        std::vector<std::size_t> hull;
        hull.reserve(lower.size() + upper.size());
        for (std::size_t k = 0; k + 1 < lower.size(); k++) hull.push_back(lower[k]);
        for (std::size_t k = 0; k + 1 < upper.size(); k++) hull.push_back(upper[k]);
        const std::size_t hull_verts = hull.size();
        boundary_dominated = (hull_verts * 2 >= nd);

        // Exact doubled hull area and bounding-box area in scaled integers.
        exact::I256 hull_area2;
        hull_area2.d[0] = hull_area2.d[1] = hull_area2.d[2] = hull_area2.d[3] = 0;
        exact::i64 hx0 = m_scaled.x[ord[0]], hx1 = hx0;
        exact::i64 hy0 = m_scaled.y[ord[0]], hy1 = hy0;
        for (std::size_t v : hull) {
            if (m_scaled.x[v] < hx0) hx0 = m_scaled.x[v];
            if (m_scaled.x[v] > hx1) hx1 = m_scaled.x[v];
            if (m_scaled.y[v] < hy0) hy0 = m_scaled.y[v];
            if (m_scaled.y[v] > hy1) hy1 = m_scaled.y[v];
        }
        for (std::size_t k = 0; k < hull.size(); k++) {
            const std::size_t a = hull[k];
            const std::size_t b = hull[(k + 1) % hull.size()];
            const exact::I256 t1 = exact::mul_i128(
                static_cast<exact::i128>(m_scaled.x[a]),
                static_cast<exact::i128>(m_scaled.y[b]));
            const exact::I256 t2 = exact::mul_i128(
                static_cast<exact::i128>(m_scaled.x[b]),
                static_cast<exact::i128>(m_scaled.y[a]));
            hull_area2 = exact::i256_add(hull_area2, exact::i256_sub(t1, t2));
        }
        if (exact::i256_sign(hull_area2) < 0) hull_area2 = exact::i256_neg(hull_area2);
        const exact::i128 bw = static_cast<exact::i128>(hx1) - hx0;
        const exact::i128 bh = static_cast<exact::i128>(hy1) - hy0;
        const exact::I256 bbox_area2 = exact::mul_i128(bw, bh);
        // Thin if the hull occupies less than 1e-6 of the bounding box.
        const exact::I256 threshold = exact::i256_div_small(bbox_area2, 1000000ULL);
        is_thin = exact::i256_cmp(hull_area2, threshold) < 0;
    }
    // Duplicate-heavy inputs are handled by the lex sweep, whose front seed
    // and exact deduplication are robust to repeated coordinates.
    const bool has_duplicates = (nd < n);
    const bool use_lex_order =
        boundary_dominated || is_thin || has_duplicates || !m_exact_fast;

    std::size_t i0 = INVALID_INDEX;
    std::size_t i1 = INVALID_INDEX;
    std::size_t i2 = INVALID_INDEX;

    if (use_lex_order) {
        // Lex sweep from the front: ord is already lexicographic.  Seed with
        // the first non-collinear triple at the front of the order.
        i0 = ord[0];
        i1 = ord[1];
        for (std::size_t k = 2; k < nd; k++) {
            const int s = m_exact_fast
                ? exact::orient_sign_fast(m_scaled.x, m_scaled.y, i0, i1, ord[k])
                : exact::orient_sign_big(m_scaled.bx, m_scaled.by, i0, i1, ord[k]);
            if (s != 0) {
                i2 = ord[k];
                break;
            }
        }
        if (i2 == INVALID_INDEX) {
            throw std::runtime_error("not triangulation");
        }
        if (orient_exact(i0, i1, i2)) {
            std::swap(i1, i2);
        }
        // Angular hash hint centre: bounding-box centre.
        m_center_x = cx;
        m_center_y = cy;
    } else {
        // Classic central seed heuristic over all input indices.
        double min_dist = std::numeric_limits<double>::max();
        for (std::size_t i = 0; i < n; i++) {
            const double d = dist(cx, cy, coords[2 * i], coords[2 * i + 1]);
            if (d < min_dist) {
                i0 = i;
                min_dist = d;
            }
        }
        const double i0x = coords[2 * i0];
        const double i0y = coords[2 * i0 + 1];

        min_dist = std::numeric_limits<double>::max();
        for (std::size_t i = 0; i < n; i++) {
            if (i == i0) continue;
            const double d = dist(i0x, i0y, coords[2 * i], coords[2 * i + 1]);
            if (d < min_dist && d > 0.0) {
                i1 = i;
                min_dist = d;
            }
        }

        double i1x = coords[2 * i1];
        double i1y = coords[2 * i1 + 1];
        double min_radius = std::numeric_limits<double>::max();
        for (std::size_t i = 0; i < n; i++) {
            if (i == i0 || i == i1) continue;
            const double r = circumradius(
                i0x, i0y, i1x, i1y, coords[2 * i], coords[2 * i + 1]);
            if (r < min_radius) {
                i2 = i;
                min_radius = r;
            }
        }
        if (!(min_radius < std::numeric_limits<double>::max())) {
            throw std::runtime_error("not triangulation");
        }

        double i2x = coords[2 * i2];
        double i2y = coords[2 * i2 + 1];

        // The float seed heuristic can land on an exactly degenerate triple
        // (duplicate-heavy or nearly-collinear input); pick the first exact
        // non-collinear third point instead.  The radial branch only runs on
        // the fast integer backend.
        if (exact::orient_sign_fast(m_scaled.x, m_scaled.y, i0, i1, i2) == 0) {
            for (std::size_t i = 0; i < n; i++) {
                if (i == i0 || i == i1) continue;
                if (exact::orient_sign_fast(m_scaled.x, m_scaled.y, i0, i1, i) != 0) {
                    i2 = i;
                    break;
                }
            }
            i2x = coords[2 * i2];
            i2y = coords[2 * i2 + 1];
        }

        if (orient_exact(i0, i1, i2)) {
            std::swap(i1, i2);
            std::swap(i1x, i2x);
            std::swap(i1y, i2y);
        }
        std::tie(m_center_x, m_center_y) =
            circumcenter(i0x, i0y, i1x, i1y, i2x, i2y);

        // Strict radial expansion order of the distinct representatives.
        // Precompute the radial key once so the sort comparator stays cheap.
        std::vector<double> rad_d2(n);
        for (std::size_t i = 0; i < n; i++) {
            rad_d2[i] = dist(m_center_x, m_center_y,
                             coords[2 * i], coords[2 * i + 1]);
        }
        std::sort(ord.begin(), ord.end(), [&](std::size_t a, std::size_t b) {
            if (rad_d2[a] != rad_d2[b]) return rad_d2[a] < rad_d2[b];
            if (coords[2 * a] != coords[2 * b])
                return coords[2 * a] < coords[2 * b];
            if (coords[2 * a + 1] != coords[2 * b + 1])
                return coords[2 * a + 1] < coords[2 * b + 1];
            return a < b;
        });
    }

    // initialize a hash table for storing edges of the advancing convex hull
    m_hash_size = static_cast<std::size_t>(std::llround(std::ceil(std::sqrt(n))));
    m_hash.resize(m_hash_size);
    std::fill(m_hash.begin(), m_hash.end(), INVALID_INDEX);

    // initialize arrays for tracking the edges of the advancing convex hull
    hull_prev.resize(n);
    hull_next.resize(n);
    hull_tri.resize(n);

    hull_start = i0;

    hull_next[i0] = hull_prev[i2] = i1;
    hull_next[i1] = hull_prev[i0] = i2;
    hull_next[i2] = hull_prev[i1] = i0;

    hull_tri[i0] = 0;
    hull_tri[i1] = 1;
    hull_tri[i2] = 2;

    m_hash[hash_key(coords[2 * i0], coords[2 * i0 + 1])] = i0;
    m_hash[hash_key(coords[2 * i1], coords[2 * i1 + 1])] = i1;
    m_hash[hash_key(coords[2 * i2], coords[2 * i2 + 1])] = i2;

    std::size_t max_triangles = n < 3 ? 1 : 2 * n - 5;
    triangles.reserve(max_triangles * 3);
    halfedges.reserve(max_triangles * 3);
    add_triangle(i0, i1, i2, INVALID_INDEX, INVALID_INDEX, INVALID_INDEX);
    for (std::size_t k = 0; k < ord.size(); k++) {
        const std::size_t i = ord[k];

        // skip the seed triangle vertices by exact coordinate (the seed
        // heuristic may have picked a duplicate copy absent from ord)
        if (coord_eq(i, i0) || coord_eq(i, i1) || coord_eq(i, i2)) continue;

        // find a visible edge on the convex hull using edge hash
        std::size_t start = 0;

        size_t key = hash_key(coords[2 * i], coords[2 * i + 1]);
        for (size_t j = 0; j < m_hash_size; j++) {
            start = m_hash[fast_mod(key + j, m_hash_size)];
            if (start != INVALID_INDEX && start != hull_next[start]) break;
        }

        start = hull_prev[start];
        size_t e = start;
        size_t q;

        while (q = hull_next[e], !orient_exact(i, e, q)) {
            e = q;
            if (e == start) {
                e = INVALID_INDEX;
                break;
            }
        }

        if (e == INVALID_INDEX) continue; // no visible edge; treat as degenerate skip

        // add the first triangle from the point
        std::size_t t = add_triangle(
            e,
            i,
            hull_next[e],
            INVALID_INDEX,
            INVALID_INDEX,
            boundary_halfedge(e));

        hull_tri[i] = legalize(t + 2);
        hull_tri[e] = t;

        // walk forward through the hull, adding more triangles and flipping recursively
        std::size_t next = hull_next[e];
        while (
            q = hull_next[next],
            orient_exact(i, next, q)) {
            t = add_triangle(next, i, q, hull_tri[i], INVALID_INDEX,
                             boundary_halfedge(next));
            hull_tri[i] = legalize(t + 2);
            hull_next[next] = next; // mark as removed
            next = q;
        }

        // walk backward from the other side, adding more triangles and flipping
        if (e == start) {
            while (
                q = hull_prev[e],
                orient_exact(i, q, e)) {
                t = add_triangle(q, i, e, INVALID_INDEX, hull_tri[e],
                                 boundary_halfedge(q));
                legalize(t + 2);
                hull_tri[q] = t;
                hull_next[e] = e; // mark as removed
                e = q;
            }
        }

        // update the hull indices
        hull_prev[i] = e;
        hull_start = e;
        hull_prev[next] = i;
        hull_next[e] = i;
        hull_next[i] = next;

        m_hash[hash_key(coords[2 * i], coords[2 * i + 1])] = i;
        m_hash[hash_key(coords[2 * e], coords[2 * e + 1])] = e;
    }

    // Publish hull_tri exactly from the final boundary halfedges: flip
    // sequences on near-degenerate inputs can leave the incremental hints
    // pointing at slots that have since become interior.
    std::fill(hull_tri.begin(), hull_tri.end(), INVALID_INDEX);
    for (std::size_t he = 0; he < halfedges.size(); he++) {
        if (halfedges[he] == INVALID_INDEX) {
            hull_tri[triangles[he]] = he;
        }
    }
}

double Delaunator::get_hull_area() {
    // Exact doubled shoelace over the hull cycle, evaluated in the same
    // integer-scaled coordinate system as the predicates and rescaled to the
    // original coordinate units.  Rounding the final integer to double gives
    // a relative error of a few ulps; the old float Kahan sum of factored
    // terms could cancel to nothing on near-collinear layouts whose true area
    // is far below the coordinate magnitudes.
    const int K = m_scaled.scale_k;
    if (m_exact_fast) {
        exact::I256 s;
        s.d[0] = s.d[1] = s.d[2] = s.d[3] = 0;
        std::size_t e = hull_start;
        do {
            const std::size_t p = hull_prev[e];
            const exact::i128 dx =
                static_cast<exact::i128>(m_scaled.x[e]) - m_scaled.x[p];
            const exact::i128 sy =
                static_cast<exact::i128>(m_scaled.y[e]) + m_scaled.y[p];
            s = exact::i256_add(s, exact::mul_i128(dx, sy));
            e = hull_next[e];
        } while (e != hull_start);
        if (exact::i256_sign(s) < 0) s = exact::i256_neg(s);
        return std::ldexp(exact::i256_to_double(s), -2 * K);
    }

    exact::Big s;  // zero
    std::size_t e = hull_start;
    do {
        const std::size_t p = hull_prev[e];
        const exact::Big dx = exact::big_sub(m_scaled.bx[e], m_scaled.bx[p]);
        const exact::Big sy = exact::big_add(m_scaled.by[e], m_scaled.by[p]);
        s = exact::big_add(s, exact::big_mul(dx, sy));
        e = hull_next[e];
    } while (e != hull_start);
    if (exact::big_sign(s) < 0) s.neg = false;  // absolute value
    return std::ldexp(exact::big_to_double(s), -2 * K);
}

std::size_t Delaunator::legalize(std::size_t a) {
    std::size_t i = 0;
    std::size_t ar = 0;
    m_edge_stack.clear();

    // recursion eliminated with a fixed-size stack
    while (true) {
        const size_t b = halfedges[a];

        /* if the pair of triangles doesn't satisfy the Delaunay condition
        * (p1 is inside the circumcircle of [p0, pl, pr]), flip them,
        * then do the same check/flip recursively for the new pair of triangles
        *
        *           pl                    pl
        *          /||\                  /  \
        *       al/ || \bl            al/    \a
        *        /  ||  \              /      \
        *       /  a||b  \    flip    /___ar___\
        *     p0\   ||   /p1   =>   p0\---bl---/p1
        *        \  ||  /              \      /
        *       ar\ || /br             b\    /br
        *          \||/                  \  /
        *           pr                    pr
        */
        const size_t a0 = 3 * (a / 3);
        ar = a0 + (a + 2) % 3;

        if (b == INVALID_INDEX) {
            if (i > 0) {
                i--;
                a = m_edge_stack[i];
                continue;
            } else {
                //i = INVALID_INDEX;
                break;
            }
        }

        const size_t b0 = 3 * (b / 3);
        const size_t al = a0 + (a + 1) % 3;
        const size_t bl = b0 + (b + 2) % 3;

        const std::size_t p0 = triangles[ar];
        const std::size_t pr = triangles[a];
        const std::size_t pl = triangles[al];
        const std::size_t p1 = triangles[bl];

        const bool illegal = in_circle_exact(p0, pr, pl, p1);

        if (illegal) {
            triangles[a] = p1;
            triangles[b] = p0;

            auto hbl = halfedges[bl];

            // If bl is a boundary halfedge, the flip makes slot a the new
            // boundary edge at the same origin vertex (p1 == triangles[bl]
            // == triangles[a] after the vertex rewrite).  Update the hull
            // hint in O(1); scanning the whole hull cycle here was quadratic
            // for point sets whose points all lie on the hull (rings).
            if (hbl == INVALID_INDEX) {
                if (hull_tri[p1] == bl) {
                    hull_tri[p1] = a;
                }
            }
            link(a, hbl);
            link(b, halfedges[ar]);
            link(ar, bl);
            std::size_t br = b0 + (b + 1) % 3;

            if (i < m_edge_stack.size()) {
                m_edge_stack[i] = br;
            } else {
                m_edge_stack.push_back(br);
            }
            i++;

        } else {
            if (i > 0) {
                i--;
                a = m_edge_stack[i];
                continue;
            } else {
                break;
            }
        }
    }
    return ar;
}

inline std::size_t Delaunator::hash_key(const double x, const double y) const {
    const double dx = x - m_center_x;
    const double dy = y - m_center_y;
    return fast_mod(
        static_cast<std::size_t>(std::llround(std::floor(pseudo_angle(dx, dy) * static_cast<double>(m_hash_size)))),
        m_hash_size);
}

bool Delaunator::orient_exact(
    std::size_t p, std::size_t q, std::size_t r) const {
    if (m_exact_fast)
        return exact::orient_custom_fast(m_scaled.x, m_scaled.y, p, q, r);
    return exact::orient_custom_big(m_scaled.bx, m_scaled.by, p, q, r);
}

bool Delaunator::in_circle_exact(
    std::size_t A, std::size_t B, std::size_t C, std::size_t P) const {
    if (m_exact_fast) {
        // Fast floating-point filter on the original binary64 coordinates.
        // The rounding margin is deliberately conservative; whenever the sign
        // is not certified (near-cocircular / near-degenerate quads) we fall
        // back to the exact integer determinant, so the decision is always the
        // exact one for the dumped coordinates.
        const double ax = coords[2 * A], ay = coords[2 * A + 1];
        const double bx = coords[2 * B], by = coords[2 * B + 1];
        const double cx = coords[2 * C], cy = coords[2 * C + 1];
        const double px = coords[2 * P], py = coords[2 * P + 1];

        const double dx = ax - px, dy = ay - py;
        const double ex = bx - px, ey = by - py;
        const double fx = cx - px, fy = cy - py;

        const double ap = dx * dx + dy * dy;
        const double bp = ex * ex + ey * ey;
        const double cp = fx * fx + fy * fy;

        const double e =
            dx * (ey * cp - bp * fy) -
            dy * (ex * cp - bp * fx) +
            ap * (ex * fy - ey * fx);

        // Conservative rounding margin from the largest coordinate difference
        // M: every determinant term is O(M^4), and the evaluation has only a
        // few dozen floating-point operations.  1024*eps*M^4 is a safe upper
        // bound; predicates inside it (near-cocircular quads) go exact.
        const double m = std::max(std::max(std::fabs(dx), std::fabs(dy)),
                          std::max(std::max(std::fabs(ex), std::fabs(ey)),
                          std::max(std::fabs(fx), std::fabs(fy))));
        const double m2 = m * m;
        const double margin = 1024.0 * std::numeric_limits<double>::epsilon() *
                              m2 * m2;
        if (e > margin) return false;  // P outside the circumcircle
        if (e < -margin) return true;  // P inside -> flip
        return exact::in_circle_fast(m_scaled.x, m_scaled.y, A, B, C, P);
    }
    return exact::in_circle_big(m_scaled.bx, m_scaled.by, A, B, C, P);
}

std::size_t Delaunator::boundary_halfedge(std::size_t v) const {
    const std::size_t hint = hull_tri[v];
    if (hint != INVALID_INDEX && hint < halfedges.size() &&
        halfedges[hint] == INVALID_INDEX && triangles[hint] == v) {
        return hint;
    }
    for (std::size_t e = 0; e < halfedges.size(); e++) {
        if (halfedges[e] == INVALID_INDEX && triangles[e] == v) return e;
    }
    return INVALID_INDEX;
}

std::size_t Delaunator::add_triangle(
    std::size_t i0,
    std::size_t i1,
    std::size_t i2,
    std::size_t a,
    std::size_t b,
    std::size_t c) {
    std::size_t t = triangles.size();
    triangles.push_back(i0);
    triangles.push_back(i1);
    triangles.push_back(i2);
    link(t, a);
    link(t + 1, b);
    link(t + 2, c);
    return t;
}

void Delaunator::link(const std::size_t a, const std::size_t b) {
    std::size_t s = halfedges.size();
    if (a == s) {
        halfedges.push_back(b);
    } else if (a < s) {
        halfedges[a] = b;
    } else {
        throw std::runtime_error("Cannot link edge");
    }
    if (b != INVALID_INDEX) {
        std::size_t s2 = halfedges.size();
        if (b == s2) {
            halfedges.push_back(a);
        } else if (b < s2) {
            halfedges[b] = a;
        } else {
            throw std::runtime_error("Cannot link edge");
        }
    }
}

} //namespace delaunator
