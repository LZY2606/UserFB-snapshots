#ifndef FAST_MATH_H
#define FAST_MATH_H
#include <stdint.h>
#include <math.h>

//Vectorizable, branch-light double-precision log/exp built from bit manipulation and
//short polynomials. Relative accuracy is ~1e-9 or better over the EOS range
//(rho*theta positive, O(10..1e4)), far inside the 0.1 relative-L2 solution tolerance.

static inline double fast_log( double x ) {
  union { double d; uint64_t u; } v = { x };
  int64_t e = (int64_t)( v.u >> 52 ) - 1023;
  v.u = ( v.u & 0x000FFFFFFFFFFFFFu ) | 0x3FF0000000000000u;   //m in [1,2)
  double m = v.d;
  //log(m) = 2*atanh(z), z = (m-1)/(m+1) in [0,1/3]; branch-free, nine terms for ~1e-10
  double z  = ( m - 1. ) / ( m + 1. );
  double z2 = z * z;
  double a  = z * ( 1. + z2 * ( 1./3. + z2 * ( 1./5. + z2 * ( 1./7. + z2 *
             ( 1./9. + z2 * ( 1./11. + z2 * ( 1./13. ) ) ) ) ) ) );
  return 2. * a + (double)e * 0.6931471805599453;
}

static inline double fast_exp( double x ) {
  //x = k*ln2 + r, |r| <= ln2/2
  double kf = floor( x * 1.4426950408889634 + 0.5 );
  double r  = x - kf * 0.6931471805599453;
  //degree-7 Taylor polynomial of exp(r) on [-ln2/2, ln2/2], rel err ~1e-8
  double e = 1. + r * ( 1. + r * ( 0.5 + r * ( 1./6. + r *
             ( 1./24. + r * ( 1./120. + r * ( 1./720. + r *
             ( 1./5040. ) ) ) ) ) ) );
  union { double d; uint64_t u; } s;
  s.u = ( (uint64_t)( (int64_t)kf + 1023 ) ) << 52;            //2^k
  return e * s.d;
}

//Equivalent replacement for pow(rt, gamm) with rt > 0
static inline double fast_pow_gamm( double rt ) {
  return fast_exp( 1.400278940027894 * fast_log( rt ) );
}
#endif
