#ifndef FRONT_H
#define FRONT_H

#include <cstring>
#include "types.h"

// front of encoded but not finalized samples
template <typename T>
class Front {
public:
  Front(uint nx, uint ny, T zero = 0)
    : zero(zero), dx(1), dy(nx + 1), dz(dy * (ny + 1)), m(mask(dx + dy + dz)),
      i(0), a(new T[m + 1]),
      bm(new uchar[(static_cast<size_t>(m) + 1 + 7) / 8])
  {
    // No ring slot holds a real sample yet; every slot read before its
    // first real push is a boundary zero.  The bitmap lets bulk zero
    // advances avoid touching the (potentially very large) sample array,
    // which keeps peak memory bounded when a corrupt stream aborts early.
    std::memset(bm, 0, (static_cast<size_t>(m) + 1 + 7) / 8);
  }
  ~Front() { delete[] a; delete[] bm; }

  // fetch neighbor relative to current sample
  const T& operator()(uint x, uint y, uint z) const
  {
    uint idx = (i - dx * x - dy * y - dz * z) & m;
    if (bm[idx >> 3] & static_cast<uchar>(1u << (idx & 7)))
      return a[idx];
    // slot was filled by a boundary zero advance (or never written):
    // its value is the constant zero used at construction
    return zero;
  }

  // add n copies of sample f to front
  void push(T f, uint n = 1)
  {
    do {
      uint idx = i++ & m;
      a[idx] = f;
      bm[idx >> 3] |= static_cast<uchar>(1u << (idx & 7));
    } while (--n);
  }

  // add n boundary-zero entries to the front without materializing them in
  // the sample array; their slots are reported as zero by operator()
  void push_zero(uint n)
  {
    do {
      uint idx = i++ & m;
      bm[idx >> 3] &= static_cast<uchar>(~(1u << (idx & 7)));
    } while (--n);
  }

  // advance front to (x, y, z) relative to current sample and fill with zeros
  void advance(uint x, uint y, uint z)
  {
    push_zero(dx * x + dy * y + dz * z);
  }

private:
  const T    zero; // default value
  const uint dx;   // front index x offset
  const uint dy;   // front index y offset
  const uint dz;   // front index z offset
  const uint m;    // index mask
  uint       i;    // modular index of current sample
  T*const    a;    // circular array of samples
  uchar*const bm;  // per-slot flag: 1 = a[idx] holds a pushed sample

  // return m = 2^k - 1 >= n - 1
  uint mask(uint n) const
  {
    for (n--; n & (n + 1); n |= n + 1);
    return n;
  }
};

#endif
