// m4_glsl_shim.hpp - minimal standard C++11 runtime that lets the GLSL 140
// subset emitted by GLSLGenerator (float vectors/matrices, constructors,
// transpose, dot and * matrix math) be compiled and executed as C++.
//
// The matrix storage follows GLSL default column-major layout:
//   Mat<C,R> has C columns, each a Vec<R>; m[c][r] is element row r, col c.
// HLSL floatRxC maps to GLSL matCxR, and the generator reorders constructor
// components accordingly, so executed values match HLSL row-major semantics.
#ifndef M4_GLSL_SHIM_HPP
#define M4_GLSL_SHIM_HPP

#include <cstdio>
#include <cstring>
#include <cmath>

namespace m4gl
{

template <int N, class T = float>
struct GVec
{
    union
    {
        T c[4];
        struct { T x, y, z, w; };
    };

    GVec() { for (int i = 0; i < 4; ++i) c[i] = T(); }
    GVec(T a) { c[0] = a; for (int i = 1; i < 4; ++i) c[i] = a; }
    GVec(T a, T b) { c[0] = a; c[1] = b; c[2] = T(); c[3] = T(); }
    GVec(T a, T b, T cc) { c[0] = a; c[1] = b; c[2] = cc; c[3] = T(); }
    GVec(T a, T b, T cc, T d) { c[0] = a; c[1] = b; c[2] = cc; c[3] = d; }

    T& operator[](int i) { return c[i]; }
    T operator[](int i) const { return c[i]; }
};

typedef GVec<2, float> vec2;
typedef GVec<3, float> vec3;
typedef GVec<4, float> vec4;
typedef GVec<2, int>   ivec2;
typedef GVec<3, int>   ivec3;
typedef GVec<4, int>   ivec4;
typedef GVec<2, unsigned> uvec2;
typedef GVec<3, unsigned> uvec3;
typedef GVec<4, unsigned> uvec4;
typedef GVec<2, bool> bvec2;
typedef GVec<3, bool> bvec3;
typedef GVec<4, bool> bvec4;

// GLSL spells the unsigned scalar type 'uint'.
typedef unsigned int uint;

template <int N, class T>
inline GVec<N, T> operator+(const GVec<N, T>& a, const GVec<N, T>& b)
{
    GVec<N, T> r;
    for (int i = 0; i < N; ++i) r.c[i] = a.c[i] + b.c[i];
    return r;
}
template <int N, class T>
inline GVec<N, T> operator-(const GVec<N, T>& a, const GVec<N, T>& b)
{
    GVec<N, T> r;
    for (int i = 0; i < N; ++i) r.c[i] = a.c[i] - b.c[i];
    return r;
}
template <int N, class T>
inline GVec<N, T> operator*(const GVec<N, T>& a, const GVec<N, T>& b)
{
    GVec<N, T> r;
    for (int i = 0; i < N; ++i) r.c[i] = a.c[i] * b.c[i];
    return r;
}
template <int N, class T>
inline GVec<N, T> operator/(const GVec<N, T>& a, const GVec<N, T>& b)
{
    GVec<N, T> r;
    for (int i = 0; i < N; ++i) r.c[i] = a.c[i] / b.c[i];
    return r;
}
template <int N, class T>
inline GVec<N, T> operator-(const GVec<N, T>& a)
{
    GVec<N, T> r;
    for (int i = 0; i < N; ++i) r.c[i] = -a.c[i];
    return r;
}
template <int N, class T>
inline GVec<N, T> operator*(const GVec<N, T>& a, T s)
{
    GVec<N, T> r;
    for (int i = 0; i < N; ++i) r.c[i] = a.c[i] * s;
    return r;
}
template <int N, class T>
inline GVec<N, T> operator*(T s, const GVec<N, T>& a) { return a * s; }

template <int N>
inline float dot(const GVec<N, float>& a, const GVec<N, float>& b)
{
    float sum = 0.0f;
    for (int i = 0; i < N; ++i) sum += a.c[i] * b.c[i];
    return sum;
}

// Mat<C,R>: C columns of R elements (GLSL matCxR / HLSL floatRxC).
template <int C, int R>
struct Mat
{
    GVec<R, float> col[C];

    Mat() {}

    // GLSL matrix indexing m[c] returns column c; m[c][r] is row r of that column.
    GVec<R, float>& operator[](int c) { return col[c]; }
    const GVec<R, float>& operator[](int c) const { return col[c]; }

    // Accepts either a flat column-major scalar sequence (C*R scalars, as
    // emitted by the constructor lowering) or C column vectors (R components).
    template <class... A>
    Mat(A... args) { int k = 0; assignArgs(k, args...); }

private:
    void assignArgs(int&) {}
    template <class X, class... Rest>
    void assignArgs(int& k, X x, Rest... rest)
    {
        putArg(k, x);
        assignArgs(k, rest...);
    }
    void putArg(int& k, double v)
    {
        col[k / R].c[k % R] = (float)v;
        ++k;
    }
    void putArg(int& k, const GVec<R, float>& v)
    {
        col[k] = v;
        ++k;
    }
};

typedef Mat<2, 2> mat2;
typedef Mat<3, 3> mat3;
typedef Mat<4, 4> mat4;
typedef Mat<2, 3> mat2x3; // HLSL float3x2
typedef Mat<2, 4> mat2x4; // HLSL float4x2
typedef Mat<3, 2> mat3x2; // HLSL float2x3
typedef Mat<3, 4> mat3x4; // HLSL float4x3
typedef Mat<4, 2> mat4x2; // HLSL float2x4
typedef Mat<4, 3> mat4x3; // HLSL float3x4

// Matrix * column vector: Mat<C,R> (R rows, C cols) * Vec<C> -> Vec<R>.
template <int C, int R>
inline GVec<R, float> operator*(const Mat<C, R>& m, const GVec<C, float>& v)
{
    GVec<R, float> r;
    for (int row = 0; row < R; ++row)
    {
        float sum = 0.0f;
        for (int col = 0; col < C; ++col)
            sum += m.col[col].c[row] * v.c[col];
        r.c[row] = sum;
    }
    return r;
}

// Row vector * matrix: Vec<R> * Mat<C,R> -> Vec<C>.
template <int C, int R>
inline GVec<C, float> operator*(const GVec<R, float>& v, const Mat<C, R>& m)
{
    GVec<C, float> r;
    for (int col = 0; col < C; ++col)
    {
        float sum = 0.0f;
        for (int row = 0; row < R; ++row)
            sum += v.c[row] * m.col[col].c[row];
        r.c[col] = sum;
    }
    return r;
}

// Matrix * matrix: Mat<C1,R1> * Mat<C2,R2> with C1 == R2 -> Mat<C2,R1>.
template <int C1, int R1, int C2, int R2>
inline Mat<C2, R1> operator*(const Mat<C1, R1>& a, const Mat<C2, R2>& b)
{
    Mat<C2, R1> r;
    for (int col2 = 0; col2 < C2; ++col2)
    {
        for (int row1 = 0; row1 < R1; ++row1)
        {
            float sum = 0.0f;
            for (int k = 0; k < C1; ++k)
                sum += a.col[k].c[row1] * b.col[col2].c[k];
            r.col[col2].c[row1] = sum;
        }
    }
    return r;
}

// GLSL transpose: Mat<C,R> -> Mat<R,C>.
template <int C, int R>
inline Mat<R, C> transpose(const Mat<C, R>& m)
{
    Mat<R, C> r;
    for (int col = 0; col < C; ++col)
        for (int row = 0; row < R; ++row)
            r.col[row].c[col] = m.col[col].c[row];
    return r;
}

// Printing helpers used by generated runners. Values are printed in HLSL
// row-major order (R rows of C components).
template <int N>
inline void print_vec(const char* name, const GVec<N, float>& v)
{
    std::printf("V %s %d", name, N);
    for (int i = 0; i < N; ++i) std::printf(" %.9g", v.c[i]);
    std::printf("\n");
}

template <int C, int R>
inline void print_mat(const char* name, const Mat<C, R>& m)
{
    std::printf("M %s %d %d", name, R, C);
    for (int row = 0; row < R; ++row)
        for (int col = 0; col < C; ++col)
            std::printf(" %.9g", m.col[col].c[row]);
    std::printf("\n");
}

} // namespace m4gl

using namespace m4gl;

#endif
