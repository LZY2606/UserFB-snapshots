/*################################################################################
  ##
  ##   Fast, numerically robust scalar random-sampling core for the
  ##   count-model workloads (Poisson, Binomial, Gamma, Beta, F).
  ##
  ##   Design notes
  ##   ------------
  ##   * Every routine is a deterministic function of the words produced by
  ##     the supplied engine, so re-seeding with the same integer seed and
  ##     replaying the same call sequence gives bit-identical output.
  ##   * Uniforms are mapped directly from the engine's top bits (no
  ##     per-call std::uniform_real_distribution construction).  The
  ##     mid-point mapping keeps U strictly inside (0,1), which makes
  ##     log-based transforms safe even for extremely small parameters.
  ##   * Gamma uses Marsaglia-Tsang for shape >= 1 and a Weibull-proposal
  ##     rejection for 0 < shape < 1 that never relies on
  ##     pow(U, 1/shape) (which underflowed to 0 and produced 0/0 in the
  ##     old gamma-ratio beta/F paths for shape ~ 1e-3).  Both the variate
  ##     and its logarithm are returned so Beta/F can combine gamma draws in
  ##     log space without underflow/NaN.
  ##   * Beta is the gamma-ratio theorem evaluated with a log-sum-exp
  ##     combination; F is the same gamma ratio combined in log space and
  ##     exponentiated once.
  ##   * Poisson uses Knuth inversion for lambda < 10 and the
  ##     Ahrens-Dieter (PTPE) modified-normal rejection for lambda >= 10,
  ##     so cost stays O(1) in the mean even for lambda in the millions.
  ##   * Binomial uses the inverse-CDF walk for n*p < 30 (oriented to the
  ##     smaller tail) and Algorithm BTPEC (Kachitvichyanukul-Schmeiser)
  ##     otherwise, giving O(1)-ish cost for n up to hundreds of thousands
  ##     and beyond.
  ##
  ##   No third-party dependency beyond the standard C++17 library.
  ################################################################################*/

#ifndef _statslib_fast_rand_core_HPP
#define _statslib_fast_rand_core_HPP

#include <cmath>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

// This header is included from the rand/*.ipp files, which are themselves
// textually included inside StatsLib's `namespace stats` (see stats.hpp).
// The single namespace below therefore resolves to stats::fast_rand.
namespace fast_rand {

// ---------------------------------------------------------------------------
// Uniform / normal primitives
// ---------------------------------------------------------------------------

template<typename T>
constexpr T inv_pow2(const int exponent) noexcept
{
    T result = T(1);
    for (int i = 0; i < exponent; ++i) {
        result *= T(0.5);
    }
    return result;
}

// Uniform on (0,1) with m-bit grid resolution (m = mantissa digits of T).
// Consumes exactly one engine word.
template<typename T, class Engine>
inline T unit01(Engine& engine) noexcept
{
    using result_t = typename Engine::result_type;
    constexpr int word_bits = std::numeric_limits<result_t>::digits;
    constexpr int mant_bits = std::numeric_limits<T>::digits;

    if constexpr (word_bits >= mant_bits) {
        const result_t word = engine();
        const result_t top = word >> (word_bits - mant_bits);
        // Mid-point of the top-m-bit bin: strictly inside (0,1).
        return (static_cast<T>(top) + T(0.5)) * inv_pow2<T>(mant_bits);
    } else {
        const result_t word = engine();
        return (static_cast<T>(word) + T(0.5)) * inv_pow2<T>(word_bits);
    }
}

// Standard normal via the polar (Box-Muller) method.
template<typename T, class Engine>
inline T normal01(Engine& engine) noexcept
{
    T u1;
    T u2;
    T s;
    do {
        u1 = T(2) * unit01<T>(engine) - T(1);
        u2 = T(2) * unit01<T>(engine) - T(1);
        s = u1 * u1 + u2 * u2;
    } while (s >= T(1) || s == T(0));

    const T radius = std::sqrt(-T(2) * std::log(s) / s);
    return u1 * radius;
}

// Standard exponential via the inverse transform.
template<typename T, class Engine>
inline T exponential01(Engine& engine) noexcept
{
    return -std::log(unit01<T>(engine));
}

// ---------------------------------------------------------------------------
// Gamma
// ---------------------------------------------------------------------------

template<typename T>
struct GammaDraw {
    T value;   // scale * G, G ~ Gamma(shape, 1)
    T logvalue; // log(value), computed without losing tiny magnitudes
};

// Draw G ~ Gamma(k, scale).  Precondition: k > 0 and scale > 0, finite.
template<typename T, class Engine>
inline GammaDraw<T> gamma_log(const T shape, const T scale, Engine& engine) noexcept
{
    const T log_scale = std::log(scale);

    if (shape < T(1)) {
        // Rejection from a Weibull(shape) proposal X = E^(1/shape),
        // E ~ Exp(1).  Target/proposal ratio is maximized at
        // x* = shape^(1/(1-shape)) with log-max
        //   h = (1-shape) * shape^(shape/(1-shape)).
        // Acceptance probability (in log form) is
        //   log U2 <= E - X - h, where X^shape = E.
        const T h = (T(1) - shape) *
                    std::pow(shape, shape / (T(1) - shape));

        for (;;) {
            const T u1 = unit01<T>(engine);
            const T e = -std::log(u1);                 // Exp(1)
            const T log_g = std::log(e) / shape;       // log(E^(1/shape))
            const T g = std::exp(log_g);               // 0 / inf only at the
                                                       // float extremes
            const T u2 = unit01<T>(engine);

            T log_accept = e - g - h;
            if (log_accept > T(0)) {
                log_accept = T(0);
            }

            if (std::log(u2) <= log_accept) {
                return GammaDraw<T>{ scale * g, log_scale + log_g };
            }
        }
    }

    // Marsaglia-Tsang for shape >= 1.
    const T d = shape - T(1) / T(3);
    const T c = (T(1) / T(3)) / std::sqrt(d);

    for (;;) {
        const T z = normal01<T>(engine);

        if (z > -T(1) / c) {
            const T w = T(1) + c * z;   // strictly positive here
            const T v = w * w * w;
            const T u = unit01<T>(engine);
            const T log_v = T(3) * std::log(w);

            const T check = T(0.5) * z * z + d * (T(1) - v + log_v);

            if (std::log(u) < check) {
                const T log_g = std::log(d) + log_v;
                return GammaDraw<T>{ d * v * scale, log_scale + log_g };
            }
        }
    }
}

template<typename T, class Engine>
inline T gamma(const T shape, const T scale, Engine& engine) noexcept
{
    return gamma_log<T>(shape, scale, engine).value;
}

// ---------------------------------------------------------------------------
// Beta (gamma-ratio theorem, log-sum-exp combination)
// ---------------------------------------------------------------------------

// Draw B ~ Beta(a, b).  Precondition: a > 0 and b > 0, finite.
// The result is always in [0, 1]; endpoint rounding to exactly 0/1 is the
// correct float64 quantization for extremely concentrated parameter pairs.
template<typename T, class Engine>
inline T beta(const T a_par, const T b_par, Engine& engine) noexcept
{
    const GammaDraw<T> x = gamma_log<T>(a_par, T(1), engine);
    const GammaDraw<T> y = gamma_log<T>(b_par, T(1), engine);

    const T log_max = (x.logvalue > y.logvalue) ? x.logvalue : y.logvalue;

    const T ex = std::exp(x.logvalue - log_max);
    const T ey = std::exp(y.logvalue - log_max);

    return ex / (ex + ey);
}

// ---------------------------------------------------------------------------
// F (variance ratio)
//
// F = (G1/k1) / (G2/k2), Gi ~ Gamma(ki, 1), ki = dfi/2 (the factor 2 of
// the chi-square scale cancels).  The ratio is combined in log space and
// exponentiated once, so a tiny denominator that lives below the double
// range (but whose log is tracked by gamma_log) does not become a 0/0 NaN
// and values that are merely large-but-finite are not prematurely turned
// into infinity by beta endpoint rounding.  exp() yields +inf only when
// the true F exceeds the floating-point range.
// ---------------------------------------------------------------------------

template<typename T, class Engine>
inline T fisher(const T df1, const T df2, Engine& engine) noexcept
{
    const GammaDraw<T> g1 = gamma_log<T>(df1 / T(2), T(1), engine);
    const GammaDraw<T> g2 = gamma_log<T>(df2 / T(2), T(1), engine);

    const T log_f = std::log(df2 / df1) + g1.logvalue - g2.logvalue;
    return std::exp(log_f);
}

// ---------------------------------------------------------------------------
// Poisson
// ---------------------------------------------------------------------------

// Draw X ~ Poisson(lambda).  Precondition: lambda >= 0 and finite.
template<typename T, class Engine>
inline T poisson(const T lambda, Engine& engine) noexcept
{
    if (lambda <= T(0)) {
        return T(0);
    }

    // Small mean: Knuth inversion.  Expected iterations == lambda.
    if (lambda < T(10)) {
        const T cutoff = std::exp(-lambda);
        long k = 0;
        T product = T(1);
        do {
            ++k;
            product *= unit01<T>(engine);
        } while (product > cutoff);
        return static_cast<T>(k - 1);
    }

    // Large mean: Ahrens-Dieter (1982) modified-normal rejection (PTPE),
    // stateless adaptation of the Algorithm PTPE used by R's rpois().
    const T sqrt_mu = std::sqrt(lambda);
    const T d = T(6) * lambda * lambda;
    const T big_l = std::floor(lambda - T(1.1484));
    const T omega = T(0.3989422804014326779399460501694) / sqrt_mu;

    const T b1 = (T(1) / T(24)) / lambda;
    const T b2 = T(0.3) * b1 * b1;
    const T c3 = (T(1) / T(7)) * b1 * b2;
    const T c2 = b2 - T(15) * c3;
    const T c1 = b1 - T(6) * b2 + T(45) * c3;
    const T c0 = T(1) - b1 + T(3) * b2 - T(15) * c3;
    const T c_hat = T(0.1069) / lambda;

    static const T fact[10] = {
        T(1), T(1), T(2), T(6), T(24), T(120),
        T(720), T(5040), T(40320), T(362880)
    };
    const T inv_sqrt_2pi = T(0.3989422804014326779399460501694);

    const T a0 = T(-0.5);
    const T a1 = T(0.3333333);
    const T a2 = T(-0.2500068);
    const T a3 = T(0.2000118);
    const T a4 = T(-0.1661269);
    const T a5 = T(0.1421878);
    const T a6 = T(-0.1384794);
    const T a7 = T(0.1250060);

    // Compute the px/py/fx/fy terms for a candidate pois.
    auto terms = [&](const T pois, const T difmuk,
                     T& px, T& py, T& fx, T& fy) {
        if (pois < T(10)) {
            const long k = static_cast<long>(pois);
            px = -lambda;
            py = std::pow(lambda, pois) / fact[k];
        } else {
            const T fk = pois;
            T del = (T(1) / T(12)) / fk;
            del = del * (T(1) - T(4.8) * del * del);

            const T v = difmuk / fk;
            if (std::fabs(v) <= T(0.25)) {
                px = fk * v * v *
                     (((((((a7 * v + a6) * v + a5) * v + a4) * v +
                        a3) * v + a2) * v + a1) * v + a0)
                     - del;
            } else {
                px = fk * std::log(T(1) + v) - difmuk - del;
            }
            py = inv_sqrt_2pi / std::sqrt(fk);
        }

        const T x = (T(0.5) - difmuk) / sqrt_mu;
        fx = -T(0.5) * x * x;
        const T x2 = x * x;
        fy = omega * (((c3 * x2 + c2) * x2 + c1) * x2 + c0);
    };

    // First proposal: a normal deviate centered at lambda.
    const T g = lambda + sqrt_mu * normal01<T>(engine);

    if (g >= T(0)) {
        const T pois = std::floor(g);

        if (pois >= big_l) {
            return pois; // immediate acceptance
        }

        const T difmuk = lambda - pois;
        const T u = unit01<T>(engine);

        // Squeeze acceptance.
        if (d * u >= difmuk * difmuk * difmuk) {
            return pois;
        }

        T px, py, fx, fy;
        terms(pois, difmuk, px, py, fx, fy);

        // Quotient (final) acceptance for the normal proposal.
        if (fy - u * fy <= py * std::exp(px - fx)) {
            return pois;
        }
    }

    // Hat region: exponential-tailed proposals around the normal shape.
    for (;;) {
        const T e_exp = exponential01<T>(engine);
        const T u = T(2) * unit01<T>(engine) - T(1);
        const T t = T(1.8) + (u < T(0) ? -e_exp : e_exp);

        if (t > T(-0.6744)) {
            const T pois = std::floor(lambda + sqrt_mu * t);

            if (pois >= T(0)) {
                const T difmuk = lambda - pois;
                T px, py, fx, fy;
                terms(pois, difmuk, px, py, fx, fy);

                // Hat acceptance.
                if (c_hat * std::fabs(u) <=
                    py * std::exp(px + e_exp) -
                    fy * std::exp(fx + e_exp)) {
                    return pois;
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Binomial
// ---------------------------------------------------------------------------

namespace detail_binom {

// Stirling correction bracket used by BTPEC's exact acceptance test:
//   S(t) = 13860 - (462 - (132 - (99 - 140/t)/t)/t)/t
template<typename T>
inline T stirling_bracket(const T t) noexcept
{
    const T inner = (T(99) - T(140) / t) / t;
    const T mid = (T(132) - inner) / t;
    const T outer = (T(462) - mid) / t;
    return T(13860) - outer;
}

} // namespace detail_binom

// Draw X ~ Binomial(n, p).  Precondition: n >= 0 integer, 0 <= p <= 1.
// Returns the count as T (integer-valued).
template<typename T, class Engine>
inline T binomial(const long long n_in, const T p_in, Engine& engine) noexcept
{
    if (n_in == 0 || p_in <= T(0)) {
        return T(0);
    }
    if (p_in >= T(1)) {
        return static_cast<T>(n_in);
    }

    // Orient to the smaller tail for the algorithm; mirror the result.
    const bool mirror = p_in > T(0.5);
    const T p = mirror ? (T(1) - p_in) : p_in;
    const T q = T(1) - p;
    const T np = static_cast<T>(n_in) * p;
    const T r = p / q;
    const T g = r * static_cast<T>(n_in + 1);

    if (np < T(30)) {
        // Inverse-CDF walk from k = 0 using the exact pmf recurrence.
        const T p0 = std::exp(static_cast<T>(n_in) * std::log1p(-p));
        T pmf = p0;
        T cdf = p0;
        const T u = unit01<T>(engine);
        long long k = 0;

        while (u >= cdf && k < n_in) {
            ++k;
            pmf *= (g / static_cast<T>(k) - r);
            cdf += pmf;
        }

        return static_cast<T>(mirror ? n_in - k : k);
    }

    // ---- Algorithm BTPEC (Kachitvichyanukul & Schmeiser, 1988) -----------
    const T ffm = np + p;
    const long long m = static_cast<long long>(ffm); // mode floor((n+1)p)
    const T fm = static_cast<T>(m);
    const T npq = np * q;

    const T p1 = static_cast<T>(
                     static_cast<long long>(T(2.195) * std::sqrt(npq) -
                                            T(4.6) * q)) +
                 T(0.5);
    const T xm = fm + T(0.5);
    const T xl = xm - p1;
    const T xr = xm + p1;
    const T c = T(0.134) + T(20.5) / (T(15.3) + fm);

    T al = (ffm - xl) / (ffm - xl * p);
    const T xll = al * (T(1) + T(0.5) * al);
    al = (xr - ffm) / (xr * q);
    const T xlr = al * (T(1) + T(0.5) * al);

    const T p2 = p1 * (T(1) + c + c);
    const T p3 = p2 + c / xll;
    const T p4 = p3 + c / xlr;

    for (;;) {
        const T u = unit01<T>(engine) * p4;
        T v = unit01<T>(engine);
        long long ix;

        if (u <= p1) {
            // Triangular (modal) region: acceptance is automatic.
            ix = static_cast<long long>(xm - p1 * v + u);
            return static_cast<T>(mirror ? n_in - ix : ix);
        }

        T x;
        if (u <= p2) {
            // Parallelogram region.
            x = xl + (u - p1) / c;
            v = v * c + T(1) - std::fabs(xm - x) / p1;
            if (v > T(1) || v <= T(0)) {
                continue;
            }
            ix = static_cast<long long>(x);
        } else if (u > p3) {
            // Right exponential tail.
            ix = static_cast<long long>(xr - std::log(v) / xlr);
            if (ix > n_in) {
                continue;
            }
            v = v * (u - p3) * xlr;
        } else {
            // Left exponential tail.
            ix = static_cast<long long>(xl + std::log(v) / xll);
            if (ix < 0) {
                continue;
            }
            v = v * (u - p2) * xll;
        }

        const long long k_abs = ix - m >= 0 ? ix - m : m - ix;

        if (k_abs <= 20 ||
            static_cast<T>(k_abs) >= npq / T(2) - T(1)) {
            // Exact relative-probability evaluation from the mode.
            T f = T(1);
            if (m < ix) {
                for (long long i = m + 1; i <= ix; ++i) {
                    f *= (g / static_cast<T>(i) - r);
                }
            } else if (m != ix) {
                for (long long i = ix + 1; i <= m; ++i) {
                    f /= (g / static_cast<T>(i) - r);
                }
            }

            if (v <= f) {
                return static_cast<T>(mirror ? n_in - ix : ix);
            }
        } else {
            // Squeezing with Stirling bounds, then the exact test.
            const T kk = static_cast<T>(k_abs);
            const T amaxp =
                (kk / npq) *
                ((kk * (kk / T(3) + T(0.625)) + T(1) / T(6)) / npq +
                 T(0.5));
            const T ynorm = -kk * kk / (T(2) * npq);
            const T alv = std::log(v);

            if (alv < ynorm - amaxp) {
                return static_cast<T>(mirror ? n_in - ix : ix);
            }

            if (alv <= ynorm + amaxp) {
                const T x1 = static_cast<T>(ix + 1);
                const T f1 = fm + T(1);
                const T z = static_cast<T>(n_in + 1 - m);
                const T w = static_cast<T>(n_in - ix + 1);
                const T z2 = z * z;
                const T x2 = x1 * x1;
                const T f2 = f1 * f1;
                const T w2 = w * w;

                const T log_ratio =
                    xm * std::log(f1 / x1) +
                    (static_cast<T>(n_in - m) + T(0.5)) *
                        std::log(z / w) +
                    static_cast<T>(ix - m) *
                        std::log(w * p / (x1 * q));

                const T correction =
                    (detail_binom::stirling_bracket<T>(f2) / f1 +
                     detail_binom::stirling_bracket<T>(z2) / z) /
                        T(166320) -
                    (detail_binom::stirling_bracket<T>(x2) / x1 +
                     detail_binom::stirling_bracket<T>(w2) / w) /
                        T(166320);

                if (alv <= log_ratio + correction) {
                    return static_cast<T>(mirror ? n_in - ix : ix);
                }
            }
        }
    }
}

} // namespace fast_rand

#endif // _statslib_fast_rand_core_HPP
