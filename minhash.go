package minhashlsh

import "math"

// The number of byte in a hash value for Minhash
const hashValueSize = 8

// Minhash represents a MinHash object.
//
// Every hash function is derived from a single 64-bit hash of the pushed
// value: h_i(x) = mul[i] * (v1(x) + i*v2(x)) (mod 2^64), where v1 and v2 are
// two independent, well-mixed, seed-keyed functions of the input and mul[i]
// is a per-slot odd multiplier.  This keeps the per-element cost to one pass
// over the key bytes plus a small constant amount of work per signature slot,
// and -- unlike deriving the slots from a weak, correlated pair of base
// hashes -- yields signatures whose per-slot agreement is a faithful estimate
// of Jaccard similarity for every input encoding (not just random-looking
// keys).
type Minhash struct {
	mw   *minWise
	seed int64
}

// minWise holds the minimum hash values of a set.  The name and shape are
// kept for compatibility with code (and benchmarks) that inspect the
// underlying signature.
type minWise struct {
	minimums []uint64
	c1, c2   uint64
	// mul[i] is the odd per-slot multiplier of hash function i.  Each
	// function is h_i(x) = mul[i] * (v1(x) + i*v2(x)) (mod 2^64), with v1
	// and v2 two independent, well-mixed, seed-keyed functions of the
	// input.  Composing the affine permutation with a per-slot bijection
	// decorrelates the individual slots, which keeps the per-slot
	// agreement estimate free of the heavy tails a plain affine family
	// shows when a single low-slope hash happens to win.
	mul []uint64
}

// mix64 is the splitmix64 finalizer: a bijective, fast 64-bit mixer.
func mix64(x uint64) uint64 {
	x ^= x >> 30
	x *= 0xbf58476d1ce4e5b9
	x ^= x >> 27
	x *= 0x94d049bb133111eb
	x ^= x >> 31
	return x
}

// fnv1a64 hashes the serialized value with FNV-1a.
func fnv1a64(b []byte) uint64 {
	h := uint64(14695981039346656037)
	for _, c := range b {
		h ^= uint64(c)
		h *= 1099511628211
	}
	return h
}

func newMinWise(seed int64, size int) *minWise {
	// Derive independent per-seed lane constants.  Using independent
	// constants (rather than a linear base hash) keeps the two permutations
	// decorrelated even when the input values differ only in their low bits.
	s := mix64(uint64(seed) + 0x243f6a8885a308d3)
	mw := &minWise{
		minimums: make([]uint64, size),
		c1:       mix64(s),
		c2:       mix64(s + 0x9e3779b97f4a7c15),
		mul:      make([]uint64, size),
	}
	for i := range mw.minimums {
		mw.minimums[i] = math.MaxUint64
	}
	for i := range mw.mul {
		mw.mul[i] = mix64(mw.c1+uint64(i)*0x9e3779b97f4a7c15) | 1
	}
	return mw
}

// NewMinhash initialize a MinHash object with a seed and the number of
// hash functions.
func NewMinhash(seed int64, numHash int) *Minhash {
	return &Minhash{
		mw:   newMinWise(seed, numHash),
		seed: int64(seed),
	}
}

// Push a new value to the MinHash object.
// The value should be serialized to byte slice.
func (m *Minhash) Push(b []byte) {
	m.mw.Push(b)
}

// Signature exports the MinHash as a list of hash values.
func (m *Minhash) Signature() []uint64 {
	return m.mw.Signature()
}

// Merge combines the signature of the other Minhash
// with this one, making this one carry the signature of
// the union.
func (m *Minhash) Merge(o *Minhash) {
	if m.seed != o.seed {
		panic("Cannot merge Minhash with different seed")
	}
	m.mw.Merge(o.mw)
}

// Push adds an element to the set.
func (m *minWise) Push(b []byte) {
	x := fnv1a64(b)
	v1 := mix64(x ^ m.c1)
	v2 := mix64(x ^ m.c2)
	// h_i = mul[i] * (v1 + i*v2); advance the affine part by v2 instead of
	// multiplying each time.
	h := v1
	for i := range m.minimums {
		if hv := h * m.mul[i]; hv < m.minimums[i] {
			m.minimums[i] = hv
		}
		h += v2
	}
}

// Merge combines the signatures of the second set, creating the signature of their union.
func (m *minWise) Merge(m2 *minWise) {
	for i, v := range m2.minimums {
		if v < m.minimums[i] {
			m.minimums[i] = v
		}
	}
}

// Signature returns a signature for the set.
func (m *minWise) Signature() []uint64 {
	return m.minimums
}

// Similarity computes an estimate for the similarity between the two sets.
func (m *minWise) Similarity(m2 *minWise) float64 {
	if len(m.minimums) != len(m2.minimums) {
		panic("minhash minimums size mismatch")
	}

	intersect := 0
	for i := range m.minimums {
		if m.minimums[i] == m2.minimums[i] {
			intersect++
		}
	}
	return float64(intersect) / float64(len(m.minimums))
}
