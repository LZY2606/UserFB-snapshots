package analysis

import "math"

// iv is a conservative unsigned closed interval over the 32-bit bit-pattern
// domain [0, math.MaxUint32]. A singleton (lo == hi) is an exact constant.
//
// The domain intentionally cannot represent unions (for example the modular
// image [0, 3] U [0xFFFC, 0xFFFF]); such cases are widened to the containing
// envelope. Exact constant operations always stay singleton, so precise
// wraparound of constants is preserved.
type iv struct {
	lo uint32
	hi uint32
}

func ivConst(c uint32) iv { return iv{lo: c, hi: c} }

func ivFull() iv { return iv{lo: 0, hi: math.MaxUint32} }

func ivRange(r U32Range) iv { return iv{lo: r.Lo, hi: r.Hi} }

func (a iv) isConst() (uint32, bool) {
	if a.lo == a.hi {
		return a.lo, true
	}
	return 0, false
}

// ivJoin returns the smallest unsigned interval containing both envelopes.
func ivJoin(a, b iv) iv {
	lo := a.lo
	if b.lo < lo {
		lo = b.lo
	}
	hi := a.hi
	if b.hi > hi {
		hi = b.hi
	}
	return iv{lo: lo, hi: hi}
}

func ivEqual(a, b iv) bool { return a.lo == b.lo && a.hi == b.hi }

// ivIntersect returns the intersection of two intervals; the second return is
// false when the intersection is empty.
func ivIntersect(a, b iv) (iv, bool) {
	lo := a.lo
	if b.lo > lo {
		lo = b.lo
	}
	hi := a.hi
	if b.hi < hi {
		hi = b.hi
	}
	if lo > hi {
		return iv{}, false
	}
	return iv{lo: lo, hi: hi}, true
}

const u32Mod = uint64(1) << 32

// ivAdd computes the envelope of (x + y) mod 2^32 for x in a, y in b.
//
// The raw sum of two contiguous intervals is the contiguous integer interval
// [a.lo+b.lo, a.hi+b.hi] evaluated in uint64 (never truncated to 32 bits before
// the modular reduction). If that interval covers a full 2^32 residues or
// crosses a wrap in a way that produces a union, the result is the full
// envelope; singleton operands always yield the exact wrapped constant.
func ivAdd(a, b iv) iv {
	sLo := uint64(a.lo) + uint64(b.lo)
	sHi := uint64(a.hi) + uint64(b.hi)
	return modIntervalU64(sLo, sHi)
}

// ivSub computes the envelope of (x - y) mod 2^32.
func ivSub(a, b iv) iv {
	dLo := int64(a.lo) - int64(b.hi)
	dHi := int64(a.hi) - int64(b.lo)
	return modIntervalI64(dLo, dHi)
}

// modIntervalU64 reduces a contiguous non-negative integer interval to its
// modular envelope mod 2^32.
func modIntervalU64(lo, hi uint64) iv {
	if hi-lo+1 >= u32Mod {
		return ivFull()
	}
	rLo := uint32(lo % u32Mod)
	rHi := uint32(hi % u32Mod)
	qLo := lo / u32Mod
	qHi := hi / u32Mod
	if qLo == qHi {
		return iv{lo: rLo, hi: rHi}
	}
	// Crosses a multiple of 2^32. With length < 2^32 the image is
	// [rLo, Max] U [0, rHi]; the single-interval hull is the whole domain.
	return ivFull()
}

// modIntervalI64 reduces a contiguous signed integer interval bounded well
// inside (-2^33, 2^33) to its modular envelope.
func modIntervalI64(lo, hi int64) iv {
	if hi-lo+1 >= int64(u32Mod) {
		return ivFull()
	}
	for lo < 0 {
		lo += int64(u32Mod)
		hi += int64(u32Mod)
	}
	return modIntervalU64(uint64(lo), uint64(hi))
}

// dyadicBlock is an aligned interval [base, base + 2^k - 1] whose low k bits
// range over every value.
type dyadicBlock struct {
	base uint32
	k    uint
}

// dyadicDecompose splits [lo, hi] into aligned dyadic blocks (at most 64).
func dyadicDecompose(lo, hi uint32) []dyadicBlock {
	var blocks []dyadicBlock
	cur := uint64(lo)
	end := uint64(hi)
	for cur <= end {
		span := end - cur + 1
		k := trailingZeros32(uint32(cur)) // maximum alignment exponent
		for (uint64(1) << k) > span {
			k--
		}
		blocks = append(blocks, dyadicBlock{base: uint32(cur), k: k})
		cur += uint64(1) << k
	}
	return blocks
}

func trailingZeros32(x uint32) uint {
	if x == 0 {
		return 32
	}
	var n uint
	for x&1 == 0 {
		x >>= 1
		n++
	}
	return n
}

// ivAndConst computes the exact hull of {x & c | x in a}.
//
// The interval is split into dyadic blocks; inside each block the free low
// bits are set to 0 (minimum) or to the mask's low bits (maximum), while the
// fixed high prefix is ANDed with the mask. Taking the global min/max gives
// the tightest single-interval envelope.
func ivAndConst(a iv, c uint32) iv {
	if k, ok := a.isConst(); ok {
		return ivConst(k & c)
	}
	var minV, maxV uint32
	first := true
	for _, blk := range dyadicDecompose(a.lo, a.hi) {
		var lowMask uint32
		if blk.k >= 32 {
			lowMask = math.MaxUint32
		} else {
			lowMask = uint32((uint64(1) << blk.k) - 1)
		}
		fixed := blk.base &^ lowMask // low k bits of an aligned base are zero
		fixedAnd := fixed & c
		lo := fixedAnd
		hi := fixedAnd | (c & lowMask)
		if first || lo < minV {
			minV = lo
		}
		if first || hi > maxV {
			maxV = hi
		}
		first = false
	}
	return iv{lo: minV, hi: maxV}
}

// ivAnd approximates i32.and of two envelopes. A constant operand is handled
// precisely via ivAndConst; two general intervals are widened to top because
// a tight envelope is not representable with this domain.
func ivAnd(a, b iv) iv {
	if c, ok := b.isConst(); ok {
		return ivAndConst(a, c)
	}
	if c, ok := a.isConst(); ok {
		return ivAndConst(b, c)
	}
	return ivFull()
}

// cmpOp enumerates the i32 comparison operations supported by the analyzer.
type cmpOp byte

const (
	cmpEq cmpOp = iota
	cmpNe
	cmpLtS
	cmpLtU
	cmpGtS
	cmpGtU
	cmpLeS
	cmpLeU
	cmpGeS
	cmpGeU
)

// cmpClass classifies a relation over two envelopes as always-true,
// always-false, or possibly both.
type cmpClass int

const (
	cmpMay cmpClass = iota
	cmpAlwaysTrue
	cmpAlwaysFalse
)

// classifyCmp evaluates op(a, b) over unsigned bit-pattern envelopes, using
// signed interpretation for the *_s operations.
func classifyCmp(op cmpOp, a, b iv) cmpClass {
	if ak, aConst := a.isConst(); aConst {
		if bk, bConst := b.isConst(); bConst {
			return boolClass(evalCmpConst(op, ak, bk))
		}
	}
	switch op {
	case cmpEq:
		if a.hi < b.lo || b.hi < a.lo {
			return cmpAlwaysFalse
		}
		if a.lo == a.hi && b.lo == b.hi && a.lo == b.lo {
			return cmpAlwaysTrue
		}
		return cmpMay
	case cmpNe:
		if a.hi < b.lo || b.hi < a.lo {
			return cmpAlwaysTrue
		}
		if a.lo == a.hi && b.lo == b.hi && a.lo == b.lo {
			return cmpAlwaysFalse
		}
		return cmpMay
	case cmpLtU:
		if a.hi < b.lo {
			return cmpAlwaysTrue
		}
		if a.lo >= b.hi {
			return cmpAlwaysFalse
		}
		return cmpMay
	case cmpLeU:
		if a.hi <= b.lo {
			return cmpAlwaysTrue
		}
		if a.lo > b.hi {
			return cmpAlwaysFalse
		}
		return cmpMay
	case cmpGtU:
		if a.lo > b.hi {
			return cmpAlwaysTrue
		}
		if a.hi <= b.lo {
			return cmpAlwaysFalse
		}
		return cmpMay
	case cmpGeU:
		if a.lo >= b.hi {
			return cmpAlwaysTrue
		}
		if a.hi < b.lo {
			return cmpAlwaysFalse
		}
		return cmpMay
	case cmpLtS, cmpLeS, cmpGtS, cmpGeS:
		asmin, asmax := signedExtrema(a)
		bsmin, bsmax := signedExtrema(b)
		switch op {
		case cmpLtS:
			if asmax < bsmin {
				return cmpAlwaysTrue
			}
			if asmin >= bsmax {
				return cmpAlwaysFalse
			}
		case cmpLeS:
			if asmax <= bsmin {
				return cmpAlwaysTrue
			}
			if asmin > bsmax {
				return cmpAlwaysFalse
			}
		case cmpGtS:
			if asmin > bsmax {
				return cmpAlwaysTrue
			}
			if asmax <= bsmin {
				return cmpAlwaysFalse
			}
		case cmpGeS:
			if asmin >= bsmax {
				return cmpAlwaysTrue
			}
			if asmax < bsmin {
				return cmpAlwaysFalse
			}
		}
		return cmpMay
	}
	return cmpMay
}

func boolClass(v bool) cmpClass {
	if v {
		return cmpAlwaysTrue
	}
	return cmpAlwaysFalse
}

// evalCmpConst evaluates op on two exact u32 bit patterns.
func evalCmpConst(op cmpOp, a, b uint32) bool {
	sa, sb := int32(a), int32(b)
	switch op {
	case cmpEq:
		return a == b
	case cmpNe:
		return a != b
	case cmpLtU:
		return a < b
	case cmpLeU:
		return a <= b
	case cmpGtU:
		return a > b
	case cmpGeU:
		return a >= b
	case cmpLtS:
		return sa < sb
	case cmpLeS:
		return sa <= sb
	case cmpGtS:
		return sa > sb
	case cmpGeS:
		return sa >= sb
	}
	return false
}

// signedExtrema returns the min/max int64 signed values represented by the u32
// interval. An interval crossing the sign boundary covers both signed tails.
func signedExtrema(a iv) (int64, int64) {
	const signBit = uint32(0x80000000)
	if a.hi < signBit {
		return int64(a.lo), int64(a.hi)
	}
	if a.lo >= signBit {
		return int64(int32(a.lo)), int64(int32(a.hi))
	}
	return int64(math.MinInt32), int64(math.MaxInt32)
}

// constraintSet returns the u32 bit-pattern set (as a union of sorted,
// disjoint intervals) that the constrained local operand must satisfy for the
// comparison, where localIsLeft says whether the constrained value is op's
// left operand; k is the constant other operand. truth=false requests the
// negated relation.
func constraintSet(op cmpOp, localIsLeft bool, k uint32, truth bool) []iv {
	if !localIsLeft {
		op = swapCmp(op)
	}
	set := trueRelationSet(op, k)
	if truth {
		return set
	}
	return complementIntervals(set)
}

func swapCmp(op cmpOp) cmpOp {
	switch op {
	case cmpLtU:
		return cmpGtU
	case cmpGtU:
		return cmpLtU
	case cmpLeU:
		return cmpGeU
	case cmpGeU:
		return cmpLeU
	case cmpLtS:
		return cmpGtS
	case cmpGtS:
		return cmpLtS
	case cmpLeS:
		return cmpGeS
	case cmpGeS:
		return cmpLeS
	default:
		return op
	}
}

const (
	signBitU32 = uint32(0x80000000)
	maxInt32U  = uint32(0x7FFFFFFF)
	maxU32     = math.MaxUint32
)

// trueRelationSet returns the set of x satisfying op(x, k) with the constant
// on the right, using the operation's signed or unsigned interpretation.
func trueRelationSet(op cmpOp, k uint32) []iv {
	switch op {
	case cmpEq:
		return []iv{ivConst(k)}
	case cmpNe:
		if k == 0 {
			return []iv{{lo: 1, hi: maxU32}}
		}
		if k == maxU32 {
			return []iv{{lo: 0, hi: maxU32 - 1}}
		}
		return []iv{{lo: 0, hi: k - 1}, {lo: k + 1, hi: maxU32}}

	case cmpLtU: // x < k
		if k == 0 {
			return nil
		}
		return []iv{{lo: 0, hi: k - 1}}
	case cmpLeU: // x <= k
		return []iv{{lo: 0, hi: k}}
	case cmpGtU: // x > k
		if k == maxU32 {
			return nil
		}
		return []iv{{lo: k + 1, hi: maxU32}}
	case cmpGeU: // x >= k
		return []iv{{lo: k, hi: maxU32}}

	case cmpLtS: // int32(x) < int32(k)
		if k == signBitU32 { // k = MinInt32
			return nil
		}
		if k < signBitU32 { // k is a non-negative signed threshold
			set := []iv{{lo: signBitU32, hi: maxU32}} // all negative x
			if k > 0 {
				set = append(set, iv{lo: 0, hi: k - 1})
			}
			return set
		}
		// Negative threshold ks = int32(k) < 0: negatives in [MinInt32, ks-1].
		return []iv{{lo: signBitU32, hi: uint32(int64(int32(k)) - 1)}}
	case cmpLeS: // int32(x) <= int32(k)
		if k == maxInt32U {
			return []iv{ivFull()}
		}
		if k < signBitU32 { // non-negative threshold
			return []iv{{lo: signBitU32, hi: maxU32}, {lo: 0, hi: k}}
		}
		return []iv{{lo: signBitU32, hi: k}} // negative threshold
	case cmpGtS: // int32(x) > int32(k)
		if k == maxInt32U {
			return nil
		}
		if k < signBitU32 { // non-negative threshold ks >= 0
			return []iv{{lo: k + 1, hi: maxInt32U}}
		}
		// Negative threshold: all non-negatives plus negatives above ks.
		set := []iv{{lo: 0, hi: maxInt32U}}
		if k != maxU32 { // ks != -1; there are negatives in [ks+1, -1]
			set = append(set, iv{lo: uint32(int64(int32(k)) + 1), hi: maxU32})
		}
		return set
	case cmpGeS: // int32(x) >= int32(k)
		if k == signBitU32 { // MinInt32
			return []iv{ivFull()}
		}
		if k < signBitU32 { // non-negative threshold
			return []iv{{lo: k, hi: maxInt32U}}
		}
		// Negative threshold: all non-negatives plus negatives from ks up.
		return []iv{{lo: 0, hi: maxInt32U}, {lo: k, hi: maxU32}}
	}
	return []iv{ivFull()}
}

// complementIntervals returns the complement of a union of sorted, disjoint
// intervals within the full uint32 domain.
func complementIntervals(set []iv) []iv {
	if len(set) == 0 {
		return []iv{ivFull()}
	}
	var out []iv
	cur := uint32(0)
	for _, s := range set {
		if s.lo > cur {
			out = append(out, iv{lo: cur, hi: s.lo - 1})
		}
		if s.hi == maxU32 {
			return out
		}
		cur = s.hi + 1
	}
	out = append(out, iv{lo: cur, hi: maxU32})
	return out
}
