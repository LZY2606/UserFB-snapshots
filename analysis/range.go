// Package analysis provides a read-only interval analysis of Wasm linear-memory
// accesses in parsed modules.
//
// AnalyzeMemoryRanges never instantiates a module, allocates linear memory, runs
// a start function or host code, and never mutates the supplied *wasm.Module or
// the binary encoding/decoding behavior of the rest of wabin.
//
// The analysis is a conservative abstract interpretation over i32 bit patterns:
// every value is approximated by an unsigned closed interval of uint32 values
// (a singleton interval is a precisely known constant). Address arithmetic is
// evaluated in uint64 so that an unsigned i32 address plus a memarg offset is
// not truncated back to 32 bits; the access width is added only for the
// bounds check against the declared minimum memory size (Min pages * 65536).
//
// Status meaning
//
//   - safe: all possible effective byte ranges of the access lie inside the
//     memory declared by the minimum page count.
//   - may_trap: the conservative envelope can reach past the declared memory
//     end (or the address is unknown enough that this cannot be ruled out).
//     This is a risk hint only; it does not prove a concrete triggering input
//     exists and says nothing about host-native memory corruption.
//   - unreachable: the static instruction has no reachable abstract path under
//     the supplied parameter ranges (for example code after an unconditional
//     return/br or inside a constant-false branch).
//
// # Completeness and termination
//
// The supported instruction set is intentionally small (see the package
// contract in memory_range_contract_test.go). Anything outside it
// (memory.grow, globals, call_indirect, br_table, recursion, i64/float/SIMD
// instructions, ...) is recorded as an UnsupportedNote with a function index
// and a Body offset and forces RangeReport.Complete to false; an incomplete
// report never supports a whole-entry "everything is safe" conclusion.
//
// Loops are analyzed at control-flow join points with a fixpoint, never by
// unrolling an iteration count. The loop-header state is merged with every
// backedge state using interval hulls. For the standard counted-loop shape
// (counter starts at 0, increments by 1 each round, guarded by an unsigned
// i < B comparison against a constant threshold) the guard constraint is used
// as a widening threshold, so the header stabilizes at [0, B-1] in a constant
// number of abstract steps for B = 65536 and B = 1073741824 alike; no B-sized
// enumeration and no 4 GiB allocation happens. When a loop has no usable
// constant guard threshold, widening jumps the growing bounds to the full
// uint32 envelope (and loop-carried intervals may be widened to top).
// Widening is a sound over-approximation: the computed fixpoint is a
// post-fixpoint envelope, so reported ranges never under-approximate the set
// of possible addresses. The worklist/iteration terminates because hull joins
// only move bounds outward and every widening step sends unstable bounds to a
// finite guard threshold or to the domain endpoints; once a bound is at a
// domain endpoint the next merge is identical and the fixpoint test succeeds.
// A defensive iteration cap forces full-envelope widening if an unexpected
// oscillation is detected; that is still a conservative result, not a
// fixed-iteration conclusion.
package analysis

import (
	"fmt"

	"github.com/tetratelabs/wabin/wasm"
)

// U32Range is a closed unsigned 32-bit interval [Lo, Hi]. Lo must be <= Hi.
//
// U32Range values constrain one i32 parameter of the analyzed root function;
// the number of supplied ranges must equal the root function's i32 parameter
// count. A singleton {C, C} constrains a parameter to the exact bit pattern C.
type U32Range struct {
	Lo uint32
	Hi uint32
}

// Status classifies one static memory access record.
type Status string

const (
	// StatusSafe means the whole conservative address envelope, including the
	// access width, is within the memory size declared by the minimum pages.
	StatusSafe Status = "safe"
	// StatusMayTrap means the envelope may cross the declared memory boundary.
	// It is a conservative risk hint, not a proof of a concrete trap input.
	StatusMayTrap Status = "may_trap"
	// StatusUnreachable means the instruction is not reachable on any abstract
	// path from the root under the supplied parameter ranges.
	StatusUnreachable Status = "unreachable"
)

// AccessKind says whether a memory instruction reads or writes linear memory.
type AccessKind string

const (
	AccessRead  AccessKind = "read"
	AccessWrite AccessKind = "write"
)

// MemoryAccess is one static memory instruction observed while analyzing the
// root and the directly-called acyclic functions it reaches.
//
// BodyOffset is the byte offset of the instruction's opcode within
// wasm.Code.Body of FunctionIndex (the same Body bytes decoded by the
// binary package; immediates follow the opcode).
//
// AddrLo/AddrHi bound the effective START address (the unsigned i32 address
// plus the memarg offset, computed in uint64) inclusively. The access width is
// not included in these bounds; it is added when checking the end of the
// accessed byte range against the memory size.
type MemoryAccess struct {
	FunctionIndex wasm.Index
	BodyOffset    int
	Kind          AccessKind
	Width         int
	AddrLo        uint64
	AddrHi        uint64
	Status        Status
}

// UnsupportedNote marks a location the analyzer could not model exactly.
//
// A note does not by itself invalidate the records already collected, but
// Complete is false when any note exists, so a report containing notes must not
// be read as a complete whole-entry safety proof.
type UnsupportedNote struct {
	FunctionIndex wasm.Index
	BodyOffset    int
	Reason        string
}

// RangeReport is the standalone result of AnalyzeMemoryRanges. All slices and
// values are owned by the report; mutating the input module or the params
// slice after the call does not affect it.
type RangeReport struct {
	// Accesses contains one record per static memory instruction in every
	// analyzed function reachable from the root (root plus its direct acyclic
	// call closure). Records for the same (function, BodyOffset) reached via
	// multiple call sites carry the union envelope over all actual argument
	// ranges. Ordering is by function index then BodyOffset.
	Accesses []MemoryAccess

	// Complete is true only when every instruction on every analyzed path was
	// in the supported subset and no recursion/unsupported feature was hit.
	Complete bool

	// Unsupported is the location-bearing list of incomplete constructs.
	Unsupported []UnsupportedNote
}

// AnalyzeMemoryRanges performs the read-only interval memory analysis of root
// in m, constraining the root's i32 parameters with params.
//
// It returns a non-nil *RangeReport whenever analysis produced a (possibly
// incomplete) result. Malformed input that violates the scanner's structural
// checks (truncated LEB immediates, out-of-range indices, inconsistent block
// nesting or stack shape, mismatched parameter counts or ranges) returns
// nil, error instead; the analyzer never panics on such input.
func AnalyzeMemoryRanges(m *wasm.Module, root wasm.Index, params []U32Range) (*RangeReport, error) {
	if m == nil {
		return nil, fmt.Errorf("analysis: nil module")
	}
	for i, r := range params {
		if r.Lo > r.Hi {
			return nil, fmt.Errorf("analysis: parameter range %d has Lo=%d > Hi=%d", i, r.Lo, r.Hi)
		}
	}

	if len(m.ImportSection) != 0 {
		return nil, fmt.Errorf("analysis: unsupported module shape: %d imports are not supported (the analyzer requires a module with no imports)", len(m.ImportSection))
	}
	if len(m.TableSection) != 0 {
		return nil, fmt.Errorf("analysis: unsupported module shape: one or more tables are not supported")
	}
	if m.MemorySection == nil {
		return nil, fmt.Errorf("analysis: unsupported module shape: no linear memory section")
	}
	if int(root) >= len(m.FunctionSection) || int(root) >= len(m.CodeSection) {
		return nil, fmt.Errorf("analysis: root function index %d is outside the defined function space (functions=%d codes=%d)", root, len(m.FunctionSection), len(m.CodeSection))
	}
	if len(m.FunctionSection) != len(m.CodeSection) {
		return nil, fmt.Errorf("analysis: function/code section length mismatch: %d != %d", len(m.FunctionSection), len(m.CodeSection))
	}

	rootType, err := resolveFunctionType(m, m.FunctionSection[root])
	if err != nil {
		return nil, err
	}
	for i, vt := range rootType.Params {
		if vt != wasm.ValueTypeI32 {
			return nil, fmt.Errorf("analysis: root function %d parameter %d has non-i32 type 0x%02x", root, i, vt)
		}
	}
	if len(rootType.Params) != len(params) {
		return nil, fmt.Errorf("analysis: root function %d has %d i32 parameters but %d ranges were supplied", root, len(rootType.Params), len(params))
	}
	if len(rootType.Results) > 1 {
		return nil, fmt.Errorf("analysis: root function %d has %d results; at most one i32 result is supported", root, len(rootType.Results))
	}
	for _, vt := range rootType.Results {
		if vt != wasm.ValueTypeI32 {
			return nil, fmt.Errorf("analysis: root function %d has non-i32 result type 0x%02x", root, vt)
		}
	}

	e := newEngine(m)
	// Copy the caller's ranges so the report/analysis never aliases params.
	rootArgs := make([]U32Range, len(params))
	copy(rootArgs, params)

	if err := e.analyzeRoot(root, rootType, rootArgs); err != nil {
		return nil, err
	}

	report := e.buildReport(root)
	return report, nil
}

// resolveFunctionType resolves a TypeSection index with a defensive bounds
// check.
func resolveFunctionType(m *wasm.Module, typeIdx wasm.Index) (*wasm.FunctionType, error) {
	if int(typeIdx) >= len(m.TypeSection) {
		return nil, fmt.Errorf("analysis: type index %d out of range (types=%d)", typeIdx, len(m.TypeSection))
	}
	t := m.TypeSection[typeIdx]
	if t == nil {
		return nil, fmt.Errorf("analysis: type section entry %d is nil", typeIdx)
	}
	return t, nil
}
