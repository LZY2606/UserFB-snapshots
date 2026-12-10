package bloom

import "math/bits"

// Integer keys
//
// Many users store numeric identifiers (row ids, user ids, offsets) in a
// filter. Encoding them to bytes and running the byte-oriented hash on every
// call is wasteful, so the methods below hash the 64-bit value directly.
// Integer keys and byte keys live in different hash spaces: AddUint64(x)
// does not make Test(bytes of x) return true, and vice versa.

// uint64Hashes returns the four base hash values for an integer key.
func uint64Hashes(x uint64) [4]uint64 {
	h1 := x * 0x9e3779b97f4a7c15
	h2 := x * 0xc2b2ae3d27d4eb4f
	return [4]uint64{
		h1, h2, bits.RotateLeft64(h1, 32), bits.RotateLeft64(h2, 32),
	}
}

// LocationsUint64 returns the list of hash locations representing an
// integer key, in the same form as Locations. The result can be passed to
// TestLocations.
func LocationsUint64(x uint64, k uint) []uint64 {
	locs := make([]uint64, k)
	h := uint64Hashes(x)
	for i := uint(0); i < k; i++ {
		locs[i] = location(h, i)
	}
	return locs
}

// AddUint64 adds an integer key to the Bloom filter. Returns the filter
// (allows chaining).
func (f *BloomFilter) AddUint64(x uint64) *BloomFilter {
	for _, l := range LocationsUint64(x, f.k) {
		f.b.Set(uint(l % uint64(f.m)))
	}
	return f
}

// TestUint64 returns true if the integer key is in the BloomFilter, false
// otherwise. If true, the result might be a false positive. If false, the
// key is definitely not in the set.
func (f *BloomFilter) TestUint64(x uint64) bool {
	return f.TestLocations(LocationsUint64(x, f.k))
}

// TestAndAddUint64 is equivalent to calling TestUint64(x) then AddUint64(x).
// Returns the result of TestUint64.
func (f *BloomFilter) TestAndAddUint64(x uint64) bool {
	present := true
	for _, l := range LocationsUint64(x, f.k) {
		i := uint(l % uint64(f.m))
		if !f.b.Test(i) {
			present = false
		}
		f.b.Set(i)
	}
	return present
}
