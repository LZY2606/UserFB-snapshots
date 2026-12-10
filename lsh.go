package minhashlsh

import (
	"bytes"
	"encoding/binary"
	"math"
	"sort"
	"unsafe"
)

const (
	integrationPrecision = 0.01

	// Stack buffer used to pack band keys.  Signatures for the LSH are
	// normally short enough to fit; larger ones fall back to a heap buffer.
	stackKeyBytes = 1024
)

type hashKeyFunc func([]uint64) string

func hashKeyFuncGen(hashValueSize int) hashKeyFunc {
	return func(sig []uint64) string {
		s := make([]byte, hashValueSize*len(sig))
		buf := make([]byte, 8)
		for i, v := range sig {
			binary.LittleEndian.PutUint64(buf, v)
			copy(s[i*hashValueSize:(i+1)*hashValueSize], buf[:hashValueSize])
		}
		return string(s)
	}
}

// appendKey appends the hash key of a band to dst, using the same encoding as
// hashKeyFuncGen: each hash value is written in little-endian order and
// truncated to hashValueSize bytes.
func appendKey(dst []byte, sig []uint64, hashValueSize int) []byte {
	switch hashValueSize {
	case 8:
		for _, v := range sig {
			dst = append(dst,
				byte(v), byte(v>>8), byte(v>>16), byte(v>>24),
				byte(v>>32), byte(v>>40), byte(v>>48), byte(v>>56))
		}
	case 4:
		for _, v := range sig {
			dst = append(dst, byte(v), byte(v>>8), byte(v>>16), byte(v>>24))
		}
	case 2:
		for _, v := range sig {
			dst = append(dst, byte(v), byte(v>>8))
		}
	default:
		var buf [8]byte
		for _, v := range sig {
			binary.LittleEndian.PutUint64(buf[:], v)
			dst = append(dst, buf[:hashValueSize]...)
		}
	}
	return dst
}

// Compute the integral of function f, lower limit a, upper limit l, and
// precision defined as the quantize step
func integral(f func(float64) float64, a, b, precision float64) float64 {
	var area float64
	for x := a; x < b; x += precision {
		area += f(x+0.5*precision) * precision
	}
	return area
}

// Probability density function for false positive
func falsePositive(l, k int) func(float64) float64 {
	return func(j float64) float64 {
		return 1.0 - math.Pow(1.0-math.Pow(j, float64(k)), float64(l))
	}
}

// Probability density function for false negative
func falseNegative(l, k int) func(float64) float64 {
	return func(j float64) float64 {
		return 1.0 - (1.0 - math.Pow(1.0-math.Pow(j, float64(k)), float64(l)))
	}
}

// Compute the cummulative probability of false negative given threshold t
func probFalseNegative(l, k int, t, precision float64) float64 {
	return integral(falseNegative(l, k), t, 1.0, precision)
}

// Compute the cummulative probability of false positive given threshold t
func probFalsePositive(l, k int, t, precision float64) float64 {
	return integral(falsePositive(l, k), 0, t, precision)
}

// optimalKL returns the optimal K and L for Jaccard similarity search,
// and the false positive and negative probabilities.
// t is the Jaccard similarity threshold.
func optimalKL(numHash int, t float64) (optK, optL int, fp, fn float64) {
	minError := math.MaxFloat64
	for l := 1; l <= numHash; l++ {
		for k := 1; k <= numHash; k++ {
			if l*k > numHash {
				continue
			}
			currFp := probFalsePositive(l, k, t, integrationPrecision)
			currFn := probFalseNegative(l, k, t, integrationPrecision)
			currErr := currFn + currFp
			if minError > currErr {
				minError = currErr
				optK = k
				optL = l
				fp = currFp
				fn = currFn
			}
		}
	}
	return
}

// entry contains the hash key (from minhash signature) and the indexed key.
// The hash key shares storage with the owning hash table's arena (see
// keyArena.put), so adding a key costs no per-band allocation.
type entry struct {
	hashKey string
	key     interface{}
}

func (e *entry) hashKeyBytes() []byte {
	return unsafe.Slice(unsafe.StringData(e.hashKey), len(e.hashKey))
}

// keyArena is an append-only byte arena split into fixed-size chunks so that
// previously returned pointers stay valid as more keys are added.
type keyArena struct {
	chunks [][]byte
	cur    []byte
	used   int
	size   int
}

func newKeyArena(size int) keyArena {
	if size < 64 {
		size = 64
	}
	return keyArena{size: size}
}

// put copies b into the arena and returns the stored bytes as a string.
// The string shares the arena's backing array, so subsequent appends do not
// invalidate it, and no extra allocation is made per key.
func (a *keyArena) put(b []byte) string {
	if a.cur == nil || a.used+len(b) > len(a.cur) {
		n := a.size
		if len(b) > n {
			n = len(b)
		}
		a.cur = make([]byte, n)
		a.chunks = append(a.chunks, a.cur)
		a.used = 0
	}
	p := &a.cur[a.used]
	copy(a.cur[a.used:], b)
	a.used += len(b)
	return unsafe.String(p, len(b))
}

// hashTable is a look-up table implemented as a slice sorted by hash keys.
// Look-up operation is implemented using binary search.
type hashTable []entry

func (h hashTable) Len() int      { return len(h) }
func (h hashTable) Swap(i, j int) { h[i], h[j] = h[j], h[i] }
func (h hashTable) Less(i, j int) bool {
	return bytes.Compare(h[i].hashKeyBytes(), h[j].hashKeyBytes()) < 0
}

// MinhashLSH represents a MinHash LSH implemented using LSH Forest
// (http://ilpubs.stanford.edu:8090/678/1/2005-14.pdf).
// It supports query-time setting of the MinHash LSH parameters
// L (number of bands) and
// K (number of hash functions per band).
type MinhashLSH struct {
	k              int
	l              int
	hashTables     []hashTable
	arenas         []keyArena
	hashKeyFunc    hashKeyFunc
	hashValueSize  int
	numIndexedKeys int
}

func newMinhashLSH(threshold float64, numHash, hashValueSize, initSize int) *MinhashLSH {
	k, l, _, _ := optimalKL(numHash, threshold)
	hashTables := make([]hashTable, l)
	arenas := make([]keyArena, l)
	recSize := k * hashValueSize
	if initSize < 1 {
		initSize = 1
	}
	for i := range hashTables {
		hashTables[i] = make(hashTable, 0, initSize)
		arenas[i] = newKeyArena(initSize * recSize)
	}
	return &MinhashLSH{
		k:              k,
		l:              l,
		hashValueSize:  hashValueSize,
		hashTables:     hashTables,
		arenas:         arenas,
		hashKeyFunc:    hashKeyFuncGen(hashValueSize),
		numIndexedKeys: 0,
	}
}

// NewMinhashLSH64 uses 64-bit hash values and pre-allocation of hash tables.
func NewMinhashLSH64(numHash int, threshold float64, initSize int) *MinhashLSH {
	return newMinhashLSH(threshold, numHash, 8, initSize)
}

// NewMinhashLSH32 uses 32-bit hash values and pre-allocation of hash tables.
// MinHash signatures with 64 bit hash values will have
// their hash values trimed.
func NewMinhashLSH32(numHash int, threshold float64, initSize int) *MinhashLSH {
	return newMinhashLSH(threshold, numHash, 4, initSize)
}

// NewMinhashLSH16 uses 16-bit hash values and pre-allocation of hash tables.
// MinHash signatures with 64 or 32 bit hash values will have
// their hash values trimed.
func NewMinhashLSH16(numHash int, threshold float64, initSize int) *MinhashLSH {
	return newMinhashLSH(threshold, numHash, 2, initSize)
}

// NewMinhashLSH is the default constructor uses 32 bit hash value
// with pre-allocation of hash tables.
var NewMinhashLSH = NewMinhashLSH32

// Params returns the LSH parameters k and l
func (f *MinhashLSH) Params() (k, l int) {
	return f.k, f.l
}

// hashKeys returns the hash keys of every band of a signature.
func (f *MinhashLSH) hashKeys(sig []uint64) []string {
	hs := make([]string, f.l)
	for i := 0; i < f.l; i++ {
		hs[i] = f.hashKeyFunc(sig[i*f.k : (i+1)*f.k])
	}
	return hs
}

// Add a key with MinHash signature into the index.
// The key won't be searchable until Index() is called.
func (f *MinhashLSH) Add(key interface{}, sig []uint64) {
	var stack [stackKeyBytes]byte
	buf := stack[:0]
	if f.k*f.hashValueSize > stackKeyBytes {
		buf = make([]byte, 0, f.k*f.hashValueSize)
	}
	// Insert keys into the hash tables by appending.
	for i := range f.hashTables {
		buf = appendKey(buf[:0], sig[i*f.k:(i+1)*f.k], f.hashValueSize)
		hk := f.arenas[i].put(buf)
		f.hashTables[i] = append(f.hashTables[i], entry{hk, key})
	}
}

// Index makes all the keys added searchable.
func (f *MinhashLSH) Index() {
	for i := range f.hashTables {
		sort.Sort(f.hashTables[i])
	}
	f.numIndexedKeys = len(f.hashTables[0])
}

// dedupeLinearLimit is the candidate count up to which duplicate keys are
// filtered with a linear scan; beyond it a temporary set is used.  The linear
// path keeps the common small-result query allocation-free apart from the
// result slice itself.
const dedupeLinearLimit = 32

// query returns the candidate key set for a signature.
func (f *MinhashLSH) query(sig []uint64) map[interface{}]bool {
	set := make(map[interface{}]bool)
	for _, key := range f.Query(sig) {
		set[key] = true
	}
	return set
}

// Query returns candidate keys given the query signature.
func (f *MinhashLSH) Query(sig []uint64) []interface{} {
	var stack [stackKeyBytes]byte
	buf := stack[:0]
	if f.k*f.hashValueSize > stackKeyBytes {
		buf = make([]byte, 0, f.k*f.hashValueSize)
	}

	var results []interface{}
	var seen map[interface{}]struct{}
	// Query hash tables using binary search.
	for i := 0; i < f.l; i++ {
		// Only search over the indexed keys.
		hashTable := f.hashTables[i][:f.numIndexedKeys]
		buf = appendKey(buf[:0], sig[i*f.k:(i+1)*f.k], f.hashValueSize)
		n := sort.Search(len(hashTable), func(x int) bool {
			return bytes.Compare(hashTable[x].hashKeyBytes(), buf) >= 0
		})
		for j := n; j < len(hashTable) && bytes.Equal(hashTable[j].hashKeyBytes(), buf); j++ {
			key := hashTable[j].key
			if seen != nil {
				if _, ok := seen[key]; ok {
					continue
				}
				seen[key] = struct{}{}
				results = append(results, key)
				continue
			}
			dup := false
			for _, r := range results {
				if r == key {
					dup = true
					break
				}
			}
			if dup {
				continue
			}
			results = append(results, key)
			if len(results) >= dedupeLinearLimit {
				seen = make(map[interface{}]struct{}, len(results))
				for _, r := range results {
					seen[r] = struct{}{}
				}
			}
		}
	}
	return results
}
