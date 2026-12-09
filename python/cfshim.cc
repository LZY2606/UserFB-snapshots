// C ABI over CuckooFilter for the Python dedupe layer (python/cuckoo.py).
// The filter is fully determined by its seed: the hash family constants are
// derived from it and the kick sequence uses the libc PRNG seeded with it.

#include <stdint.h>
#include <stdlib.h>

#include "cuckoofilter.h"

namespace {

uint64_t g_hash_seed = 0;

uint64_t SplitMix64(uint64_t &x) {
  uint64_t z = (x += 0x9e3779b97f4a7c15ULL);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}

// Same construction as cuckoofilter::TwoIndependentMultiplyShift, but the
// constants come from the filter seed instead of std::random_device.
class SeededMultiplyShift {
  unsigned __int128 multiply_, add_;

 public:
  SeededMultiplyShift() {
    uint64_t s = g_hash_seed;
    multiply_ = ((unsigned __int128)SplitMix64(s) << 64) | SplitMix64(s);
    add_ = ((unsigned __int128)SplitMix64(s) << 64) | SplitMix64(s);
  }

  uint64_t operator()(uint64_t key) const {
    return (add_ + multiply_ * static_cast<decltype(multiply_)>(key)) >> 64;
  }
};

// 17-bit semi-sorted fingerprints: ~0.004% false positive rate at 4 slots/bucket.
typedef cuckoofilter::CuckooFilter<uint64_t, 17, cuckoofilter::PackedTable,
                                   SeededMultiplyShift>
    Filter;

}  // namespace

extern "C" {

void *cf_new(uint64_t capacity, uint64_t seed) {
  g_hash_seed = seed;
  srand((unsigned)(seed ^ (seed >> 32)));
  return new Filter(capacity);
}

void cf_free(void *h) { delete static_cast<Filter *>(h); }

int cf_add(void *h, uint64_t key) {
  return static_cast<Filter *>(h)->Add(key);
}

int cf_contains(void *h, uint64_t key) {
  return static_cast<Filter *>(h)->Contain(key) == cuckoofilter::Ok;
}

// For each key: seen[i] = 1 if the filter already reports it, otherwise the
// key is inserted and seen[i] = 0. Returns the number of keys that could not
// be inserted because the filter is full.
size_t cf_check_and_add(void *h, const uint64_t *keys, size_t n,
                        uint8_t *seen) {
  Filter *f = static_cast<Filter *>(h);
  size_t rejected = 0;
  for (size_t i = 0; i < n; i++) {
    if (f->Contain(keys[i]) == cuckoofilter::Ok) {
      seen[i] = 1;
    } else {
      seen[i] = 0;
      if (f->Add(keys[i]) != cuckoofilter::Ok) rejected++;
    }
  }
  return rejected;
}

void cf_contains_many(void *h, const uint64_t *keys, size_t n, uint8_t *out) {
  Filter *f = static_cast<Filter *>(h);
  for (size_t i = 0; i < n; i++) {
    out[i] = f->Contain(keys[i]) == cuckoofilter::Ok;
  }
}

uint64_t cf_size(void *h) { return static_cast<Filter *>(h)->Size(); }

uint64_t cf_bytes(void *h) { return static_cast<Filter *>(h)->SizeInBytes(); }
}
