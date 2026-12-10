/*********************************************************************
  Numexpr - Fast numerical array expression evaluator for NumPy.

      License: MIT
      Author:  See AUTHORS.txt

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

/*
 * fast_reduce.hpp -- single-threaded, cache-friendly reduction engine.
 *
 * The classic VM reduces one output element at a time: NpyIter buffers a
 * 1024-element chunk of the reduction axis (so every reduction is a strided
 * walk) and the bytecode loop loads/stores the accumulator from memory for
 * every element.  Reducing a C-order matrix along a column or a Fortran-order
 * matrix along a row therefore strides through memory with an accumulator
 * round-trip per element, which is roughly an order of magnitude slower than
 * NumPy.
 *
 * This engine handles the common "short elementwise expression followed by
 * sum/prod/min/max" case directly on contiguous arrays.  Opcode dispatch is
 * hoisted out of the element loop: the straight-line prefix is pattern-matched
 * once into a monomorphic, inlinable policy (bare input, unary, one binary op,
 * or a two-op chain such as x*x + c), and the tiled reduction loop keeps a
 * cache-resident tile of accumulators while walking memory in storage order.
 * For every individual output the reduction axis is traversed in strict
 * order, so NaN handling, signed zero, integer wrap-around and floating-point
 * results are bit-for-bit identical to the virtual machine.
 *
 * Eligibility is deliberately conservative: a single uniform numeric kind
 * (all registers i/l/f/d of that kind), simple arithmetic and contiguous,
 * non-broadcasting inputs.  Anything not recognized is rejected up-front and
 * the caller runs the unchanged virtual machine.
 */

#ifndef NUMEXPR_FAST_REDUCE_HPP
#define NUMEXPR_FAST_REDUCE_HPP

#include <cstddef>
#include <cstring>
#include <cmath>
#include <cstdlib>
#include <climits>

/* The opcode enum (OP_SUM_DDN, OP_ADD_DDD, ...) is provided by
 * interpreter.hpp, which must be included before this header. */

namespace fast_reduce {

enum ReduceKind { RED_SUM, RED_PROD, RED_MIN, RED_MAX };
enum Kind { K_I, K_L, K_F, K_D };

/* Elementwise operations supported inside a reduction prefix. */
enum EwOp { EW_COPY, EW_NEG, EW_ADD, EW_SUB, EW_MUL, EW_DIV };

static inline char kind_char(Kind k) {
    switch (k) {
        case K_I: return 'i';
        case K_L: return 'l';
        case K_F: return 'f';
        case K_D: return 'd';
    }
    return 0;
}

/* Classify the final reduction opcode.  32-bit integer min/max are excluded
 * because the VM deliberately raises while filling its (too large) identity. */
static inline bool reduce_info(unsigned char op, ReduceKind &rk, Kind &k) {
    switch (op) {
        case OP_SUM_IIN:  rk = RED_SUM;  k = K_I; return true;
        case OP_SUM_LLN:  rk = RED_SUM;  k = K_L; return true;
        case OP_SUM_FFN:  rk = RED_SUM;  k = K_F; return true;
        case OP_SUM_DDN:  rk = RED_SUM;  k = K_D; return true;
        case OP_PROD_IIN: rk = RED_PROD; k = K_I; return true;
        case OP_PROD_LLN: rk = RED_PROD; k = K_L; return true;
        case OP_PROD_FFN: rk = RED_PROD; k = K_F; return true;
        case OP_PROD_DDN: rk = RED_PROD; k = K_D; return true;
        case OP_MIN_LLN:  rk = RED_MIN;  k = K_L; return true;
        case OP_MIN_FFN:  rk = RED_MIN;  k = K_F; return true;
        case OP_MIN_DDN:  rk = RED_MIN;  k = K_D; return true;
        case OP_MAX_LLN:  rk = RED_MAX;  k = K_L; return true;
        case OP_MAX_FFN:  rk = RED_MAX;  k = K_F; return true;
        case OP_MAX_DDN:  rk = RED_MAX;  k = K_D; return true;
        default: return false;
    }
}

/* Map a prefix opcode to its elementwise operation (uniform-kind only).
 * Returns false for anything we do not evaluate here. */
static inline bool ew_opcode(unsigned char op, EwOp &ew) {
    switch (op) {
        case OP_COPY_II: case OP_COPY_LL:
        case OP_COPY_FF: case OP_COPY_DD:
            ew = EW_COPY; return true;
        case OP_NEG_II: case OP_NEG_LL:
        case OP_NEG_FF: case OP_NEG_DD:
            ew = EW_NEG; return true;
        case OP_ADD_III: case OP_ADD_LLL:
        case OP_ADD_FFF: case OP_ADD_DDD:
            ew = EW_ADD; return true;
        case OP_SUB_III: case OP_SUB_LLL:
        case OP_SUB_FFF: case OP_SUB_DDD:
            ew = EW_SUB; return true;
        case OP_MUL_III: case OP_MUL_LLL:
        case OP_MUL_FFF: case OP_MUL_DDD:
            ew = EW_MUL; return true;
        case OP_DIV_III: case OP_DIV_LLL:
        case OP_DIV_FFF: case OP_DIV_DDD:
#ifdef USE_VML
            return false;                 // VML vector division; do not touch
#else
            ew = EW_DIV; return true;
#endif
        default:
            return false;
    }
}

static inline bool ew_is_unary(EwOp e) {
    return e == EW_COPY || e == EW_NEG;
}

struct Instr {
    EwOp ew;
    unsigned char dest;
    unsigned char a;
    unsigned char b;   // 0xff for unary
};

struct Shape {
    ReduceKind rkind;
    Kind kind;
    int n_inputs;
    int n_constants;
    int r_end;
    const char *fullsig;
    int src_reg;
    Instr ins[8];
    int nins;
};

/* Validate bytecode and decode the uniform-kind prefix. */
static bool analyze(const unsigned char *program, int prog_len,
                    const char *fullsig, int r_end, int n_inputs,
                    int n_constants, Shape &sh) {
    std::memset(&sh, 0, sizeof(sh));
    if (prog_len < 4 || prog_len % 4 != 0) return false;

    ReduceKind rk; Kind k;
    if (!reduce_info(program[prog_len - 4], rk, k)) return false;
    const char kc = kind_char(k);
    for (int r = 0; r < r_end; ++r)
        if (fullsig[r] != kc) return false;

    sh.rkind = rk;
    sh.kind = k;
    sh.fullsig = fullsig;
    sh.r_end = r_end;
    sh.n_inputs = n_inputs;
    sh.n_constants = n_constants;
    sh.src_reg = program[prog_len - 2];
    sh.nins = 0;

    for (int pc = 0; pc < prog_len - 4; pc += 4) {
        unsigned char op = program[pc];
        if (op == OP_NOOP) continue;
        EwOp ew;
        if (!ew_opcode(op, ew)) return false;
        /* A fused negation can be contracted by the compiler into the
         * following add/multiply (acc + (-x) -> acc - x), which changes NaN
         * sign propagation versus the VM (which materializes -x first).  To
         * stay bit-for-bit identical, run negating prefixes on the classic
         * engine rather than risk the contraction. */
        if (ew == EW_NEG) return false;
        if (sh.nins >= 8) return false;
        Instr &in = sh.ins[sh.nins++];
        in.ew = ew;
        in.dest = program[pc + 1];
        in.a = program[pc + 2];
        in.b = ew_is_unary(ew) ? 0xff : program[pc + 3];
        if (in.dest == 0 || in.dest >= r_end) return false;
        if (in.a >= r_end) return false;
        if (!ew_is_unary(ew) && in.b >= r_end) return false;
    }
    if (sh.src_reg >= r_end) return false;
    return true;
}

/* ---- monomorphic operand sources and expression policies ---------------- */

template <typename T>
struct Source {
    const T *ptr;   // non-null => input array indexed by flat; null => constant
    T cval;
    inline T get(npy_intp flat) const {
        return ptr ? ptr[flat] : cval;
    }
};

template <typename T, EwOp EW>
inline T ew_apply(T x, T y) {
    switch (EW) {
        case EW_ADD: return x + y;
        case EW_SUB: return x - y;
        case EW_MUL: return x * y;
        case EW_DIV:
            if (std::is_floating_point<T>::value) return x / y;
            return y ? x / y : 0;
        default: return x;
    }
}

/* Bare input (no elementwise prefix). */
template <typename T>
struct PolBare {
    Source<T> a;
    inline T eval(npy_intp i) const { return a.get(i); }
};

/* One binary op over two sources. */
template <typename T, EwOp EW>
struct PolBinary {
    Source<T> a, b;
    inline T eval(npy_intp i) const {
        return ew_apply<T, EW>(a.get(i), b.get(i));
    }
};

/* Two-op chain: an inner binary op over two sources, then a binary op with a
 * third source (e.g. x*x + c, a*b - c). */
template <typename T, EwOp EW2, EwOp EW1>
struct PolChain {
    Source<T> x, y, c;
    inline T eval(npy_intp i) const {
        T inner = ew_apply<T, EW1>(x.get(i), y.get(i));
        return ew_apply<T, EW2>(inner, c.get(i));
    }
};

/* ---- identities and combines (mirror the VM reduction opcodes) ---------- */

template <typename T, ReduceKind RK> inline T identity_value();
template <> inline int identity_value<int, RED_SUM>(void) { return 0; }
template <> inline int identity_value<int, RED_PROD>(void) { return 1; }
template <> inline int identity_value<int, RED_MIN>(void) { return INT_MAX; }
template <> inline int identity_value<int, RED_MAX>(void) { return INT_MIN; }
template <> inline long long identity_value<long long, RED_SUM>(void) { return 0; }
template <> inline long long identity_value<long long, RED_PROD>(void) { return 1; }
template <> inline long long identity_value<long long, RED_MIN>(void) { return LLONG_MAX; }
template <> inline long long identity_value<long long, RED_MAX>(void) { return LLONG_MIN; }
template <> inline float identity_value<float, RED_SUM>(void) { return 0.0f; }
template <> inline float identity_value<float, RED_PROD>(void) { return 1.0f; }
template <> inline float identity_value<float, RED_MIN>(void) { return (float)NAN; }
template <> inline float identity_value<float, RED_MAX>(void) { return (float)NAN; }
template <> inline double identity_value<double, RED_SUM>(void) { return 0.0; }
template <> inline double identity_value<double, RED_PROD>(void) { return 1.0; }
template <> inline double identity_value<double, RED_MIN>(void) { return (double)NAN; }
template <> inline double identity_value<double, RED_MAX>(void) { return (double)NAN; }

template <typename T, ReduceKind RK>
inline T combine(T acc, T x) {
    switch (RK) {
        case RED_SUM: return acc + x;
        case RED_PROD: return acc * x;
        case RED_MIN:
            if (std::is_floating_point<T>::value) return std::fmin(acc, x);
            return (T)std::fmin((double)acc, (double)x);
        case RED_MAX:
            if (std::is_floating_point<T>::value) return std::fmax(acc, x);
            return (T)std::fmax((double)acc, (double)x);
    }
    return acc;
}

/* ---- tiled runners (policy evaluated per element, accumulators tiled) --- */

template <typename T, ReduceKind RK, typename POL>
static bool tiled_c_order(int ndim, const npy_intp *shape, int axis,
                          const POL &pol, T *out, int tile) {
    npy_intp suffix = 1, prefix = 1;
    for (int d = axis + 1; d < ndim; ++d) suffix *= shape[d];
    for (int d = 0; d < axis; ++d) prefix *= shape[d];
    const npy_intp R = shape[axis], S = suffix;

    T *acc = (T *)std::malloc((std::size_t)tile * sizeof(T));
    if (acc == NULL) return false;
    for (npy_intp p = 0; p < prefix; ++p) {
        for (npy_intp t0 = 0; t0 < S; t0 += tile) {
            npy_intp tn = S - t0;
            if (tn > tile) tn = tile;
            for (npy_intp j = 0; j < tn; ++j)
                acc[j] = identity_value<T, RK>();
            for (npy_intp r = 0; r < R; ++r) {
                npy_intp rowbase = (p * R + r) * S + t0;
                for (npy_intp j = 0; j < tn; ++j) {
                    T x = pol.eval(rowbase + j);
                    acc[j] = combine<T, RK>(acc[j], x);
                }
            }
            T *dst = out + (p * S + t0);
            for (npy_intp j = 0; j < tn; ++j)
                dst[j] = acc[j];
        }
    }
    std::free(acc);
    return true;
}

template <typename T, ReduceKind RK, typename POL>
static bool tiled_f_order(int ndim, const npy_intp *shape, int axis,
                          const POL &pol, T *out, int tile) {
    npy_intp fast = 1, slow = 1;
    for (int d = 0; d < axis; ++d) fast *= shape[d];
    for (int d = axis + 1; d < ndim; ++d) slow *= shape[d];
    const npy_intp R = shape[axis], Fn = fast;

    T *acc = (T *)std::malloc((std::size_t)tile * sizeof(T));
    if (acc == NULL) return false;
    for (npy_intp s = 0; s < slow; ++s) {
        for (npy_intp t0 = 0; t0 < Fn; t0 += tile) {
            npy_intp tn = Fn - t0;
            if (tn > tile) tn = tile;
            for (npy_intp j = 0; j < tn; ++j)
                acc[j] = identity_value<T, RK>();
            for (npy_intp r = 0; r < R; ++r) {
                npy_intp base = (s * R + r) * Fn + t0;
                for (npy_intp j = 0; j < tn; ++j) {
                    T x = pol.eval(base + j);
                    acc[j] = combine<T, RK>(acc[j], x);
                }
            }
            T *dst = out + (s * Fn + t0);
            for (npy_intp j = 0; j < tn; ++j)
                dst[j] = acc[j];
        }
    }
    std::free(acc);
    return true;
}

template <typename T, ReduceKind RK, typename POL>
static bool launch_tiled(bool fortran, int ndim, const npy_intp *shape,
                         int axis, const POL &pol, T *out, int tile) {
    if (fortran)
        return tiled_f_order<T, RK, POL>(ndim, shape, axis, pol, out, tile);
    return tiled_c_order<T, RK, POL>(ndim, shape, axis, pol, out, tile);
}

/* Resolve a register to an operand source: input array pointer or constant. */
template <typename T>
static bool make_source(const Shape &sh, int reg, char *const *input_base,
                        char *const *mem, Source<T> &s) {
    if (reg >= 1 && reg <= sh.n_inputs) {
        s.ptr = reinterpret_cast<const T *>(input_base[reg]);
        return true;
    }
    if (reg > sh.n_inputs &&
        reg <= sh.n_inputs + sh.n_constants) {
        s.ptr = NULL;
        std::memcpy(&s.cval, mem[reg], sizeof(T));
        return true;
    }
    return false;
}

/*
 * Pattern-match the decoded prefix and run the matching monomorphic kernel.
 * Returns false (no error set) when the shape is not one we specialize, so the
 * caller falls back to the VM.
 */
template <typename T, ReduceKind RK>
static bool run_typed(const Shape &sh, bool fortran, int ndim,
                      const npy_intp *shape, int axis,
                      char *const *input_base, char *const *mem,
                      void *outv, int tile) {
    T *out = (T *)outv;

    /* No prefix: the reduction source must itself be an input. */
    if (sh.nins == 0) {
        if (!(sh.src_reg >= 1 && sh.src_reg <= sh.n_inputs))
            return false;
        PolBare<T> pol;
        if (!make_source<T>(sh, sh.src_reg, input_base, mem, pol.a))
            return false;
        return launch_tiled<T, RK, PolBare<T> >(fortran, ndim, shape, axis,
                                                pol, out, tile);
    }

    /* The last instruction must produce the reduction source register. */
    const Instr &last = sh.ins[sh.nins - 1];
    if (last.dest != sh.src_reg)
        return false;

    if (sh.nins == 1) {
        if (ew_is_unary(last.ew)) {
            /* EW_NEG never reaches here (rejected during analysis); EW_COPY
             * is just an identity read. */
            if (last.ew != EW_COPY)
                return false;
            PolBare<T> pol;
            if (!make_source<T>(sh, last.a, input_base, mem, pol.a))
                return false;
            return launch_tiled<T, RK, PolBare<T> >(fortran, ndim, shape,
                                                    axis, pol, out, tile);
        }
        /* Single binary op. */
        Source<T> a, b;
        if (!make_source<T>(sh, last.a, input_base, mem, a)) return false;
        if (!make_source<T>(sh, last.b, input_base, mem, b)) return false;
        switch (last.ew) {
            case EW_ADD: { PolBinary<T, EW_ADD> p{a,b};
                return launch_tiled<T,RK,PolBinary<T,EW_ADD> >(fortran,ndim,shape,axis,p,out,tile); }
            case EW_SUB: { PolBinary<T, EW_SUB> p{a,b};
                return launch_tiled<T,RK,PolBinary<T,EW_SUB> >(fortran,ndim,shape,axis,p,out,tile); }
            case EW_MUL: { PolBinary<T, EW_MUL> p{a,b};
                return launch_tiled<T,RK,PolBinary<T,EW_MUL> >(fortran,ndim,shape,axis,p,out,tile); }
            case EW_DIV: { PolBinary<T, EW_DIV> p{a,b};
                return launch_tiled<T,RK,PolBinary<T,EW_DIV> >(fortran,ndim,shape,axis,p,out,tile); }
            default: return false;
        }
    }

    /* Two-op chain: the penultimate (binary) instruction feeds one operand of
     * the last op; the other operand is a plain source. */
    if (sh.nins == 2) {
        const Instr &inner = sh.ins[0];
        if (ew_is_unary(inner.ew))
            return false;  // unary prefixes are handled/fallback above
        if (inner.dest != last.a && inner.dest != last.b)
            return false;
        bool inner_on_a = (inner.dest == last.a);
        int outer_reg = inner_on_a ? last.b : last.a;
        Source<T> outer_src;
        if (!make_source<T>(sh, outer_reg, input_base, mem, outer_src))
            return false;
        Source<T> x, y, c;
        if (!make_source<T>(sh, inner.a, input_base, mem, x)) return false;
        if (!make_source<T>(sh, inner.b, input_base, mem, y)) return false;
        c = outer_src;
        EwOp e1 = inner.ew, e2 = last.ew;
        #define FR_CHAIN(E1, E2) \
            if (e1 == E1 && e2 == E2) { \
                PolChain<T,E2,E1> p{x,y,c}; \
                return launch_tiled<T,RK,PolChain<T,E2,E1> >(fortran,ndim,shape,axis,p,out,tile); \
            }
        FR_CHAIN(EW_ADD, EW_ADD) FR_CHAIN(EW_ADD, EW_SUB)
        FR_CHAIN(EW_ADD, EW_MUL) FR_CHAIN(EW_ADD, EW_DIV)
        FR_CHAIN(EW_SUB, EW_ADD) FR_CHAIN(EW_SUB, EW_SUB)
        FR_CHAIN(EW_SUB, EW_MUL) FR_CHAIN(EW_SUB, EW_DIV)
        FR_CHAIN(EW_MUL, EW_ADD) FR_CHAIN(EW_MUL, EW_SUB)
        FR_CHAIN(EW_MUL, EW_MUL) FR_CHAIN(EW_MUL, EW_DIV)
        FR_CHAIN(EW_DIV, EW_ADD) FR_CHAIN(EW_DIV, EW_SUB)
        FR_CHAIN(EW_DIV, EW_MUL) FR_CHAIN(EW_DIV, EW_DIV)
        #undef FR_CHAIN
        return false;
    }

    return false;  // longer prefixes run on the classic VM
}

/* Top-level dispatch over numeric kind and reduction kind. */
static bool run(const Shape &sh, bool fortran, int ndim,
                const npy_intp *shape, int axis,
                char *const *input_base, char *const *mem,
                void *out, int tile) {
    #define CALL(T, RK) \
        return run_typed<T, RK>(sh, fortran, ndim, shape, axis, \
                                input_base, mem, out, tile)
    switch (sh.kind) {
        case K_I:
            switch (sh.rkind) {
                case RED_SUM:  CALL(int, RED_SUM);
                case RED_PROD: CALL(int, RED_PROD);
                case RED_MIN:  CALL(int, RED_MIN);
                case RED_MAX:  CALL(int, RED_MAX);
            }
            break;
        case K_L:
            switch (sh.rkind) {
                case RED_SUM:  CALL(long long, RED_SUM);
                case RED_PROD: CALL(long long, RED_PROD);
                case RED_MIN:  CALL(long long, RED_MIN);
                case RED_MAX:  CALL(long long, RED_MAX);
            }
            break;
        case K_F:
            switch (sh.rkind) {
                case RED_SUM:  CALL(float, RED_SUM);
                case RED_PROD: CALL(float, RED_PROD);
                case RED_MIN:  CALL(float, RED_MIN);
                case RED_MAX:  CALL(float, RED_MAX);
            }
            break;
        case K_D:
            switch (sh.rkind) {
                case RED_SUM:  CALL(double, RED_SUM);
                case RED_PROD: CALL(double, RED_PROD);
                case RED_MIN:  CALL(double, RED_MIN);
                case RED_MAX:  CALL(double, RED_MAX);
            }
            break;
    }
    #undef CALL
    return false;
}

} // namespace fast_reduce

#endif // NUMEXPR_FAST_REDUCE_HPP
