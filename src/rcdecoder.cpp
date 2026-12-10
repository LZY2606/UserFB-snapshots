#include <cstddef>
#include "rcdecoder.h"

// initialize decoder
void RCdecoder::init()
{
  error = false;
  get(4);
}

// decode a bit
bool RCdecoder::decode()
{
  if (error || range == 0) {
    error = true;
    return false;
  }
  range >>= 1;
  bool s = (code >= low + range);
  if (s)
    low += range;
  normalize();
  return s;
}

// decode a symbol using probability modeling
uint RCdecoder::decode(RCmodel* rm)
{
  if (error)
    return 0;
  rm->normalize(range);
  if (range == 0) {
    // corrupted range state; avoid division by zero and stop decoding
    error = true;
    return 0;
  }
  uint l = (code - low) / range;
  // A valid cumulative position lies within the model's full frequency
  // scale.  Truncated or corrupted input can drive l out of range, which
  // would otherwise make the model's search table read out of bounds.
  if (l >= rm->frequency_total()) {
    error = true;
    return 0;
  }
  uint r;
  uint s = rm->decode(l, r);
  low += range * l;
  range *= r;
  normalize();
  return s;
}

// decode a number s : 0 <= s < 2^n <= 2^16
uint RCdecoder::decode_shift(uint n)
{
  if (error)
    return 0;
  if (range == 0) {
    error = true;
    return 0;
  }
  range >>= n;
  if (range == 0) {
    error = true;
    return 0;
  }
  uint s = (code - low) / range;
  low += range * s;
  normalize();
  return s;
}

// decode a number s : 0 <= s < n <= 2^16
uint RCdecoder::decode_ratio(uint n)
{
  if (error || range == 0 || n == 0) {
    error = true;
    return 0;
  }
  range /= n;
  if (range == 0) {
    error = true;
    return 0;
  }
  uint s = (code - low) / range;
  low += range * s;
  normalize();
  return s;
}

// normalize the range and input data
void RCdecoder::normalize()
{
  if (range == 0) {
    // A zero range cannot be renormalized; mark the stream invalid instead
    // of looping forever shifting zero.
    error = true;
    return;
  }
  while (!((low ^ (low + range)) >> 24)) {
    // top 8 bits are fixed; output them
    get(1);
    range <<= 8;
    if (range == 0) {
      error = true;
      return;
    }
  }
  if (!(range >> 16)) {
    // top 8 bits are not fixed but range is small;
    // fudge range to avoid carry and input 16 bits
    get(2);
    range = -low;
    if (range == 0)
      error = true;
  }
}
