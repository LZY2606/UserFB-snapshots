#ifndef CODEC_H
#define CODEC_H

#include "fpzip.h"
#include "types.h"

#include <cstddef>

#ifndef FPZIP_FP
  #error "floating-point mode FPZIP_FP not defined"
#elif FPZIP_FP < 1 || FPZIP_FP > 4
  #error "invalid floating-point mode FPZIP_FP"
#endif

// Validate the array metadata carried in an FPZ header.  The precision
// rules are those documented at the top of the public fpzip.h header:
//   prec == 0  -> full precision
//   float      -> 2..32 bits
//   double     -> 4..64 bits, in steps of two
// Every dimension must be a non-negative value representable in the FPZ
// int fields, and the total number of elements and bytes must not overflow
// size_t.  On success the total element count and total byte count are
// returned (optional).
inline bool
fpzip_validate_header(const FPZ* fpz,
                      size_t* count_out = 0,
                      size_t* bytes_out = 0)
{
  if (fpz == 0)
    return false;

  if (fpz->type != FPZIP_TYPE_FLOAT && fpz->type != FPZIP_TYPE_DOUBLE)
    return false;

  const int prec = fpz->prec;
  if (prec != 0) {
    if (fpz->type == FPZIP_TYPE_FLOAT) {
      if (prec < 2 || prec > 32)
        return false;
    }
    else {
      if (prec < 4 || prec > 64 || (prec & 1) != 0)
        return false;
    }
  }

  // dimensions are stored in signed int fields; negative values are invalid
  if (fpz->nx < 0 || fpz->ny < 0 || fpz->nz < 0 || fpz->nf < 0)
    return false;

  const int dims[4] = { fpz->nx, fpz->ny, fpz->nz, fpz->nf };
  size_t count = 1;
  for (int i = 0; i < 4; i++) {
    size_t d = static_cast<size_t>(static_cast<unsigned int>(dims[i]));
    if (d == 0) {
      count = 0;
      break;
    }
    if (count > static_cast<size_t>(-1) / d)
      return false;
    count *= d;
  }

  const size_t elemsize =
    (fpz->type == FPZIP_TYPE_FLOAT ? sizeof(float) : sizeof(double));
  if (count != 0 && count > static_cast<size_t>(-1) / elemsize)
    return false;
  const size_t bytes = count * elemsize;

  if (count_out != 0)
    *count_out = count;
  if (bytes_out != 0)
    *bytes_out = bytes;
  return true;
}

#if FPZIP_FP == FPZIP_FP_INT
// identity map for integer arithmetic
template <typename T, unsigned width>
struct PCmap<T, width, T> {
  typedef T Domain;
  typedef T Range;
  static const uint bits = width;
  static const T    mask = ~T(0) >> (bitsizeof(T) - bits);
  Range forward(Domain d) const { return d & mask; }
  Domain inverse(Range r) const { return r & mask; }
  Domain identity(Domain d) const { return d & mask; }
};
#endif

#define FPZ_MAJ_VERSION 0x0110
#define FPZ_MIN_VERSION FPZIP_FP

#endif
