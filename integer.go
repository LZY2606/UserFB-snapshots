package bloom

import "math/bits"

// Integer keys
//
// Many users store numeric identifiers (row ids, user ids, offsets) in a
// filter. Encoding them to bytes and running the byte-oriented hash on every
// call is wasteful, so the methods below hash the 64-bit value directly.
// Integer keys and byte keys live in different hash spaces: AddUint64(x)
// does not make Test(bytes of x) return true, and vice versa.

// mix64 is the 64-bit finalizer used by murmur3 and splitmix64. It is a
// bijection with full avalanche: every output bit depends on every input
// bit. A plain multiplicative hash (x * C) is not enough here, because the
// low bits of x*C depend only on the low bits of x. Keys that vary mostly
// in their high bits (fixed-stride offsets, timestamps, sharded ids) then
// collide heavily once the hash is reduced modulo m, especially when m is
// a power of two.
func mix64(x uint64) uint64 {
	x ^= x >> 33
	x *= 0xff51afd7ed558ccd
	x ^= x >> 33
	x *= 0xc4ceb9fe1a85ec53
	x ^= x >> 33
	return x
}

// uint64Hash returns the two base hash values for an integer key. The k
// locations of the key are derived from them by double hashing: location
// i is h1 + i*h2, wrapping at 2^64, reduced modulo m by the caller.
func uint64Hash(x uint64) (h1, h2 uint64) {
	// The added constant keeps x away from the all-zero fixpoint of
	// mix64, so every key, including 0, gets a nonzero h1. h2 reuses the
	// mixed bits rotated by half a word: it is uniform, and its low 32
	// bits are disjoint from h1's, so the two halves stay independent
	// even when m is a power of two and only low bits survive the
	// reduction.
	h1 = mix64(x + 0x9e3779b97f4a7c15)
	h2 = bits.RotateLeft64(h1, 32)
	return
}

// uint64FastPath reports whether the integer methods can index the
// bitset's words directly: every location is below m, so the bitset must
// hold at least m bits.
func (f *BloomFilter) uint64FastPath(m uint64) bool {
	return m != 0 && m <= uint64(f.b.Len())
}

// LocationsUint64 returns the list of hash locations representing an
// integer key, in the same form as Locations. The result can be passed to
// TestLocations.
func LocationsUint64(x uint64, k uint) []uint64 {
	locs := make([]uint64, k)
	h1, h2 := uint64Hash(x)
	for i := uint(0); i < k; i++ {
		locs[i] = h1
		h1 += h2
	}
	return locs
}

// AddUint64 adds an integer key to the Bloom filter. Returns the filter
// (allows chaining).
func (f *BloomFilter) AddUint64(x uint64) *BloomFilter {
	h1, h2 := uint64Hash(x)
	m := uint64(f.m)
	k := f.k
	if f.uint64FastPath(m) {
		words := f.b.Words()
		w := h1
		for i := uint(0); i < k; i++ {
			r := w % m
			words[r>>6] |= uint64(1) << (r & 63)
			w += h2
		}
		return f
	}
	// Rare path: the bitset holds fewer than m bits (or m is zero or
	// enormous). Go through the BitSet API, which extends the bitset on
	// Set and reports false beyond its length on Test.
	w := h1
	for i := uint(0); i < k; i++ {
		f.b.Set(uint(w % m))
		w += h2
	}
	return f
}

// TestUint64 returns true if the integer key is in the BloomFilter, false
// otherwise. If true, the result might be a false positive. If false, the
// key is definitely not in the set.
func (f *BloomFilter) TestUint64(x uint64) bool {
	h1, h2 := uint64Hash(x)
	m := uint64(f.m)
	k := f.k
	if f.uint64FastPath(m) {
		words := f.b.Words()
		w := h1
		acc := uint64(1)
		for i := uint(0); i < k; i++ {
			r := w % m
			acc &= words[r>>6] >> (r & 63)
			w += h2
		}
		return acc&1 != 0
	}
	w := h1
	for i := uint(0); i < k; i++ {
		if !f.b.Test(uint(w % m)) {
			return false
		}
		w += h2
	}
	return true
}

// TestAndAddUint64 is equivalent to calling TestUint64(x) then AddUint64(x).
// Returns the result of TestUint64.
func (f *BloomFilter) TestAndAddUint64(x uint64) bool {
	h1, h2 := uint64Hash(x)
	m := uint64(f.m)
	k := f.k
	if f.uint64FastPath(m) {
		words := f.b.Words()
		w := h1
		present := uint64(1)
		for i := uint(0); i < k; i++ {
			r := w % m
			present &= words[r>>6] >> (r & 63)
			words[r>>6] |= uint64(1) << (r & 63)
			w += h2
		}
		return present&1 != 0
	}
	present := true
	w := h1
	for i := uint(0); i < k; i++ {
		l := uint(w % m)
		if !f.b.Test(l) {
			present = false
		}
		f.b.Set(l)
		w += h2
	}
	return present
}
