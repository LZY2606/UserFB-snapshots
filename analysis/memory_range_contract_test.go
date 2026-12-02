package analysis_test

// memory_range_contract_test.go is the delivery contract for the read-only
// interval memory-range analysis in package analysis. Every well-formed module
// below is constructed as a real wasm.Module, encoded with
// binary.EncodeModule and decoded again with binary.DecodeModule (the genuine
// round trip), and only then handed to analysis.AnalyzeMemoryRanges. Expected
// Body offsets (byte offset of the opcode inside Code.Body) and ranges are
// listed as literals independently of the analyzer implementation.
//
// TestMemoryLoops additionally runs a tiny independent concrete finite
// interpreter over the small-B loop modules as a cross-check. The B=65536 and
// B=1073741824 loops are analyzed only; they are never enumerated and no
// multi-gigabyte memory is allocated.

import (
	"bytes"
	"fmt"
	"testing"

	"github.com/tetratelabs/wabin/analysis"
	"github.com/tetratelabs/wabin/binary"
	"github.com/tetratelabs/wabin/leb128"
	"github.com/tetratelabs/wabin/wasm"
)

// ---------------------------------------------------------------------------
// Construction / assertion helpers
// ---------------------------------------------------------------------------

func u32leb(v uint32) []byte { return leb128.EncodeUint32(v) }
func i32leb(v int32) []byte  { return leb128.EncodeInt32(v) }

// bodyBuilder assembles a Code.Body byte slice.
type bodyBuilder struct{ b []byte }

func (bb *bodyBuilder) op(op byte) int {
	off := len(bb.b)
	bb.b = append(bb.b, op)
	return off
}
func (bb *bodyBuilder) raw(x ...byte)  { bb.b = append(bb.b, x...) }
func (bb *bodyBuilder) u(v uint32)     { bb.b = append(bb.b, u32leb(v)...) }
func (bb *bodyBuilder) s(v int32)      { bb.b = append(bb.b, i32leb(v)...) }
func (bb *bodyBuilder) index(v uint32) { bb.b = append(bb.b, byte(v)) } // single-byte indices used here
func (bb *bodyBuilder) memarg(align, offset uint32) {
	bb.u(align)
	bb.u(offset)
}
func (bb *bodyBuilder) bytes() []byte { return bb.b }

func funcType(params, results []wasm.ValueType) *wasm.FunctionType {
	return &wasm.FunctionType{Params: params, Results: results}
}

func moduleWith(memMin uint32, types []*wasm.FunctionType, fnTypes []uint32, codes []*wasm.Code) *wasm.Module {
	return &wasm.Module{
		TypeSection:     types,
		FunctionSection: fnTypes,
		MemorySection:   &wasm.Memory{Min: memMin},
		CodeSection:     codes,
	}
}

func roundTripModule(t *testing.T, m *wasm.Module) *wasm.Module {
	t.Helper()
	raw := binary.EncodeModule(m)
	m2, err := binary.DecodeModule(raw, wasm.CoreFeaturesV1)
	if err != nil {
		t.Fatalf("binary.Encode/Decode round trip failed: %v", err)
	}
	if len(m2.CodeSection) != len(m.CodeSection) {
		t.Fatalf("round trip code count mismatch: %d vs %d", len(m2.CodeSection), len(m.CodeSection))
	}
	for i, c := range m.CodeSection {
		if !bytes.Equal(m2.CodeSection[i].Body, c.Body) {
			t.Fatalf("round trip changed Body of function %d", i)
		}
	}
	return m2
}

func analyzeOK(t *testing.T, m *wasm.Module, root wasm.Index, params []analysis.U32Range) *analysis.RangeReport {
	t.Helper()
	rep, err := analysis.AnalyzeMemoryRanges(m, root, params)
	if err != nil {
		t.Fatalf("AnalyzeMemoryRanges returned unexpected error: %v\n%s", err, dumpModule(m))
	}
	if rep == nil {
		t.Fatalf("AnalyzeMemoryRanges returned nil report without error")
	}
	return rep
}

func accessMap(rep *analysis.RangeReport) map[[2]int]analysis.MemoryAccess {
	idx := map[[2]int]analysis.MemoryAccess{}
	for _, a := range rep.Accesses {
		idx[[2]int{int(a.FunctionIndex), a.BodyOffset}] = a
	}
	return idx
}

func noteMap(rep *analysis.RangeReport) map[[2]int]analysis.UnsupportedNote {
	idx := map[[2]int]analysis.UnsupportedNote{}
	for _, n := range rep.Unsupported {
		idx[[2]int{int(n.FunctionIndex), n.BodyOffset}] = n
	}
	return idx
}

func requireAccess(t *testing.T, rep *analysis.RangeReport, f wasm.Index, off int) analysis.MemoryAccess {
	t.Helper()
	a, ok := accessMap(rep)[[2]int{int(f), off}]
	if !ok {
		t.Fatalf("missing access record f=%d off=%d; report:\n%s", f, off, dumpReport(rep))
	}
	return a
}

func requireNoAccess(t *testing.T, rep *analysis.RangeReport, f wasm.Index, off int) {
	t.Helper()
	if _, ok := accessMap(rep)[[2]int{int(f), off}]; ok {
		t.Fatalf("unexpected access record f=%d off=%d; report:\n%s", f, off, dumpReport(rep))
	}
}

func requireNote(t *testing.T, rep *analysis.RangeReport, f wasm.Index, off int, wantSub string) analysis.UnsupportedNote {
	t.Helper()
	n, ok := noteMap(rep)[[2]int{int(f), off}]
	if !ok {
		t.Fatalf("missing unsupported note f=%d off=%d; notes=%+v", f, off, rep.Unsupported)
	}
	if wantSub != "" && !containsStr(n.Reason, wantSub) {
		t.Fatalf("note reason %q does not contain %q", n.Reason, wantSub)
	}
	return n
}

func containsStr(s, sub string) bool {
	for i := 0; i+len(sub) <= len(s); i++ {
		if s[i:i+len(sub)] == sub {
			return true
		}
	}
	return false
}

func dumpReport(rep *analysis.RangeReport) string {
	var b []byte
	b = append(b, fmt.Sprintf("Complete=%v\n", rep.Complete)...)
	for _, a := range rep.Accesses {
		b = append(b, fmt.Sprintf("  ACC f=%d off=%d %s w=%d addr=[%d,%d] %s\n",
			a.FunctionIndex, a.BodyOffset, a.Kind, a.Width, a.AddrLo, a.AddrHi, a.Status)...)
	}
	for _, n := range rep.Unsupported {
		b = append(b, fmt.Sprintf("  NOTE f=%d off=%d %s\n", n.FunctionIndex, n.BodyOffset, n.Reason)...)
	}
	return string(b)
}

func dumpModule(m *wasm.Module) string {
	var b []byte
	for i, c := range m.CodeSection {
		b = append(b, fmt.Sprintf("code[%d] locals=%v body=%x\n", i, c.LocalTypes, c.Body)...)
	}
	return string(b)
}

func assertAccess(t *testing.T, a analysis.MemoryAccess, kind analysis.AccessKind, width int, lo, hi uint64, status analysis.Status) {
	t.Helper()
	if a.Kind != kind || a.Width != width {
		t.Errorf("f=%d off=%d kind/width = %s/%d, want %s/%d", a.FunctionIndex, a.BodyOffset, a.Kind, a.Width, kind, width)
	}
	if a.AddrLo != lo || a.AddrHi != hi {
		t.Errorf("f=%d off=%d addr envelope = [%d,%d], want [%d,%d]", a.FunctionIndex, a.BodyOffset, a.AddrLo, a.AddrHi, lo, hi)
	}
	if a.Status != status {
		t.Errorf("f=%d off=%d status = %s, want %s", a.FunctionIndex, a.BodyOffset, a.Status, status)
	}
}

// countedLoopBody builds the canonical counted loop with the store at Body
// offset 10 (the bytes before the store opcode are fixed):
//
//	i32.const 0; local.set 0
//	loop (empty)
//	  i32.const 0          ;; stored value
//	  local.get 0          ;; address i
//	  <storeOp> align=0 offset=memOff
//	  local.get 0; i32.const 1; i32.add; local.tee 0
//	  i32.const B; i32.lt_u; br_if 0
//	end (loop); end (function)
func countedLoopBody(B uint32, storeOp byte, memOff uint32) []byte {
	var bb bodyBuilder
	bb.op(wasm.OpcodeI32Const)
	bb.s(0)
	bb.op(wasm.OpcodeLocalSet)
	bb.index(0)

	bb.op(wasm.OpcodeLoop)
	bb.raw(0x40) // empty blocktype

	bb.op(wasm.OpcodeI32Const) // stored value
	bb.s(0)
	bb.op(wasm.OpcodeLocalGet) // address
	bb.index(0)
	bb.op(storeOp)
	bb.memarg(0, memOff)

	bb.op(wasm.OpcodeLocalGet)
	bb.index(0)
	bb.op(wasm.OpcodeI32Const)
	bb.s(1)
	bb.op(wasm.OpcodeI32Add)
	bb.op(wasm.OpcodeLocalTee)
	bb.index(0)

	bb.op(wasm.OpcodeI32Const)
	bb.s(int32(B))
	bb.op(wasm.OpcodeI32LtU)
	bb.op(wasm.OpcodeBrIf)
	bb.index(0)

	bb.op(wasm.OpcodeEnd) // loop end
	bb.op(wasm.OpcodeEnd) // function end
	return bb.bytes()
}

// ---------------------------------------------------------------------------
// Independent small-state concrete finite interpreter (cross-check only)
// ---------------------------------------------------------------------------

type miniIns struct {
	op     byte
	u      uint32
	i      int32
	memOff uint32
}

func miniDecode(body []byte) []miniIns {
	r := bytes.NewReader(body)
	var out []miniIns
	for r.Len() > 0 {
		op, err := r.ReadByte()
		if err != nil {
			break
		}
		in := miniIns{op: op}
		switch op {
		case wasm.OpcodeI32Const:
			v, _, _ := leb128.DecodeInt32(r)
			in.i = v
		case wasm.OpcodeLocalGet, wasm.OpcodeLocalSet, wasm.OpcodeLocalTee,
			wasm.OpcodeBrIf, wasm.OpcodeBr, wasm.OpcodeCall:
			v, _, _ := leb128.DecodeUint32(r)
			in.u = v
		case wasm.OpcodeLoop, wasm.OpcodeBlock, wasm.OpcodeIf:
			_, _ = r.ReadByte() // blocktype in the test modules is a single byte
		case wasm.OpcodeI32Store8, wasm.OpcodeI32Store, wasm.OpcodeI32Load8U, wasm.OpcodeI32Load:
			_, _, _ = leb128.DecodeUint32(r) // alignment
			o, _, _ := leb128.DecodeUint32(r)
			in.memOff = o
		}
		out = append(out, in)
	}
	return out
}

type miniVM struct {
	ins    []miniIns
	locals []uint32
	stack  []uint32
	addrs  []uint64
	steps  int
}

func (vm *miniVM) pop() uint32 {
	v := vm.stack[len(vm.stack)-1]
	vm.stack = vm.stack[:len(vm.stack)-1]
	return v
}

// runMiniConcrete executes the canonical loop bytecode concretely. It has a
// hard step budget and is only invoked for B <= 8, so it never enumerates a
// billion iterations.
func runMiniConcrete(body []byte, nLocals int) ([]uint64, error) {
	ins := miniDecode(body)
	loopEnd := map[int]int{}
	var ctl []int
	for i, in := range ins {
		switch in.op {
		case wasm.OpcodeLoop:
			ctl = append(ctl, i)
		case wasm.OpcodeEnd:
			if len(ctl) > 0 {
				h := ctl[len(ctl)-1]
				ctl = ctl[:len(ctl)-1]
				loopEnd[h] = i
			}
		}
	}
	vm := &miniVM{ins: ins, locals: make([]uint32, nLocals)}
	var loopStack []int
	pc := 0
	for pc < len(ins) {
		vm.steps++
		if vm.steps > 2_000_000 {
			return nil, fmt.Errorf("mini interpreter step budget exhausted")
		}
		in := ins[pc]
		switch in.op {
		case wasm.OpcodeLoop:
			loopStack = append(loopStack, pc)
			pc++
		case wasm.OpcodeEnd:
			if len(loopStack) > 0 && loopEnd[loopStack[len(loopStack)-1]] == pc {
				loopStack = loopStack[:len(loopStack)-1]
			}
			pc++
		case wasm.OpcodeI32Const:
			vm.stack = append(vm.stack, uint32(in.i))
			pc++
		case wasm.OpcodeLocalGet:
			vm.stack = append(vm.stack, vm.locals[in.u])
			pc++
		case wasm.OpcodeLocalSet:
			vm.locals[in.u] = vm.pop()
			pc++
		case wasm.OpcodeLocalTee:
			v := vm.pop()
			vm.locals[in.u] = v
			vm.stack = append(vm.stack, v)
			pc++
		case wasm.OpcodeI32Add:
			b := vm.pop()
			a := vm.pop()
			vm.stack = append(vm.stack, a+b)
			pc++
		case wasm.OpcodeI32LtU:
			b := vm.pop()
			a := vm.pop()
			if a < b {
				vm.stack = append(vm.stack, 1)
			} else {
				vm.stack = append(vm.stack, 0)
			}
			pc++
		case wasm.OpcodeI32Store8, wasm.OpcodeI32Store:
			addr := uint64(vm.pop()) + uint64(in.memOff) // top is address
			_ = vm.pop()                                 // stored value
			vm.addrs = append(vm.addrs, addr)
			pc++
		case wasm.OpcodeBrIf:
			cond := vm.pop()
			if cond != 0 {
				depth := int(in.u)
				target := loopStack[len(loopStack)-1-depth]
				pc = target + 1 // loop body start
			} else {
				pc++
			}
		default:
			pc++
		}
	}
	return vm.addrs, nil
}

func mustMiniAddrs(t *testing.T, body []byte, nLocals int) []uint64 {
	t.Helper()
	addrs, err := runMiniConcrete(body, nLocals)
	if err != nil {
		t.Fatalf("finite interpreter: %v", err)
	}
	return addrs
}

// ---------------------------------------------------------------------------
// TestMemoryBranches: if/else merge, stale comparison invalidation,
// cross-level br stack cleanup, constant-false unreachable access.
// ---------------------------------------------------------------------------

func TestMemoryBranches(t *testing.T) {
	i32t := wasm.ValueTypeI32

	t.Run("if_else_guard_refines_both_arms", func(t *testing.T) {
		// Root (param i32 p), p in [0,100].
		//   local.get p; i32.const 50; i32.lt_u; if
		//     then: store8 at p          (true edge  p < 50 -> [0,49])
		//     else: store8 at p          (false edge p >= 50 -> [50,100])
		var bb bodyBuilder
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0) // off 0
		bb.op(wasm.OpcodeI32Const)
		bb.s(50)                 // off 2 (single sleb byte 0x32)
		bb.op(wasm.OpcodeI32LtU) // off 4
		bb.op(wasm.OpcodeIf)     // off 5
		bb.raw(0x40)             // empty blocktype
		bb.op(wasm.OpcodeI32Const)
		bb.s(1) // off 7: stored value
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0)                              // off 9
		thenStore := bb.op(wasm.OpcodeI32Store8) // off 11 (expected literal)
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeElse) // off 14
		bb.op(wasm.OpcodeI32Const)
		bb.s(2) // off 15
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0)                              // off 17
		elseStore := bb.op(wasm.OpcodeI32Store8) // off 19 (expected literal)
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeEnd) // off 22 if end
		bb.op(wasm.OpcodeEnd) // off 23 function end

		if thenStore != 11 || elseStore != 19 {
			t.Fatalf("test layout changed: thenStore=%d elseStore=%d (want 11,19)", thenStore, elseStore)
		}

		m := moduleWith(1,
			[]*wasm.FunctionType{funcType([]wasm.ValueType{i32t}, nil)},
			[]uint32{0},
			[]*wasm.Code{{Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, []analysis.U32Range{{Lo: 0, Hi: 100}})
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		assertAccess(t, requireAccess(t, rep, 0, 11), analysis.AccessWrite, 1, 0, 49, analysis.StatusSafe)
		assertAccess(t, requireAccess(t, rep, 0, 19), analysis.AccessWrite, 1, 50, 100, analysis.StatusSafe)
	})

	t.Run("stale_comparison_not_retroactive_to_rewritten_local", func(t *testing.T) {
		// Root (param i32 p), p in [0,200]. The comparison p <u 10 is built
		// first and its result stays on the stack; then slot 0 is rewritten to
		// the constant 5 (via local.set consuming a fresh value). The stale
		// comparison is consumed by `if`; neither arm may tighten the NEW
		// slot 0 with the OLD guard. Both arm stores must be reachable at 5.
		var bb bodyBuilder
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0) // off 0
		bb.op(wasm.OpcodeI32Const)
		bb.s(10)                 // off 2
		bb.op(wasm.OpcodeI32LtU) // off 4: stale cond on stack
		bb.op(wasm.OpcodeI32Const)
		bb.s(5)                    // off 5: new value
		bb.op(wasm.OpcodeLocalSet) // off 7: rewrite slot 0
		bb.index(0)
		bb.op(wasm.OpcodeIf) // off 9
		bb.raw(0x40)
		bb.op(wasm.OpcodeI32Const)
		bb.s(0) // off 11 value
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0)                              // off 13
		thenStore := bb.op(wasm.OpcodeI32Store8) // off 15
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeElse) // off 18
		bb.op(wasm.OpcodeI32Const)
		bb.s(0) // off 19
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0)                              // off 21
		elseStore := bb.op(wasm.OpcodeI32Store8) // off 23
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeEnd) // off 26
		bb.op(wasm.OpcodeEnd) // off 27

		if thenStore != 15 || elseStore != 23 {
			t.Fatalf("test layout changed: thenStore=%d elseStore=%d (want 15,23)", thenStore, elseStore)
		}

		m := moduleWith(1,
			[]*wasm.FunctionType{funcType([]wasm.ValueType{i32t}, nil)},
			[]uint32{0},
			[]*wasm.Code{{Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, []analysis.U32Range{{Lo: 0, Hi: 200}})
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		thenA := requireAccess(t, rep, 0, 15)
		elseA := requireAccess(t, rep, 0, 23)
		assertAccess(t, thenA, analysis.AccessWrite, 1, 5, 5, analysis.StatusSafe)
		assertAccess(t, elseA, analysis.AccessWrite, 1, 5, 5, analysis.StatusSafe)
	})

	t.Run("cross_level_br_discards_inner_operands", func(t *testing.T) {
		// Root (param i32 q), q in [100,200], plus one i32 local (slot 1).
		//
		// block $outer (result i32)
		//   block $mid
		//     block $inner
		//       i32.const 7          ;; discarded junk
		//       local.get q          ;; payload for $outer
		//       br 2                 ;; targets $outer: stack cut to outer base + [q]
		//     end
		//   end
		//   i32.const 999           ;; unreachable fallthrough text
		// end
		// local.set 1               ;; the merged outer result is q
		// i32.const 0; local.get 1; i32.store8 0 0
		var bb bodyBuilder
		outer := bb.op(wasm.OpcodeBlock) // off 0
		bb.raw(0x7f)                     // outer result i32
		mid := bb.op(wasm.OpcodeBlock)   // off 2
		bb.raw(0x40)
		inner := bb.op(wasm.OpcodeBlock) // off 4
		bb.raw(0x40)
		bb.op(wasm.OpcodeI32Const)
		bb.s(7) // off 6
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0)                   // off 8: q
		brOff := bb.op(wasm.OpcodeBr) // off 10
		bb.u(2)                       // depth 2 -> outer
		bb.op(wasm.OpcodeEnd)         // off 12 inner end
		bb.op(wasm.OpcodeEnd)         // off 13 mid end
		bb.op(wasm.OpcodeI32Const)    // off 14 (unreachable text)
		bb.s(999)                     // sleb 999 = e7 07 (2 bytes)
		bb.op(wasm.OpcodeEnd)         // off 17 outer end
		bb.op(wasm.OpcodeLocalSet)    // off 18
		bb.index(1)
		bb.op(wasm.OpcodeI32Const) // off 20 stored value
		bb.s(0)
		bb.op(wasm.OpcodeLocalGet) // off 22
		bb.index(1)
		storeOff := bb.op(wasm.OpcodeI32Store8) // off 24
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeEnd) // off 27 function end

		if outer != 0 || mid != 2 || inner != 4 || brOff != 10 || storeOff != 24 {
			t.Fatalf("test layout changed: outer=%d mid=%d inner=%d br=%d store=%d", outer, mid, inner, brOff, storeOff)
		}

		m := moduleWith(1,
			[]*wasm.FunctionType{funcType([]wasm.ValueType{i32t}, nil)},
			[]uint32{0},
			[]*wasm.Code{{LocalTypes: []wasm.ValueType{i32t}, Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, []analysis.U32Range{{Lo: 100, Hi: 200}})
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		assertAccess(t, requireAccess(t, rep, 0, 24), analysis.AccessWrite, 1, 100, 200, analysis.StatusSafe)
	})

	t.Run("constant_false_branch_access_is_unreachable", func(t *testing.T) {
		// i32.const 0; if <store at const 300> end; <store at 0>.
		// The then arm is statically dead; its memory record is unreachable.
		var bb bodyBuilder
		bb.op(wasm.OpcodeI32Const)
		bb.s(0)              // off 0 condition
		bb.op(wasm.OpcodeIf) // off 2
		bb.raw(0x40)
		bb.op(wasm.OpcodeI32Const)
		bb.s(7) // off 4 stored value
		bb.op(wasm.OpcodeI32Const)
		bb.s(300)                                // off 6 address 300 (sleb ac 02)
		deadStore := bb.op(wasm.OpcodeI32Store8) // off 9
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeEnd) // off 12 if end
		bb.op(wasm.OpcodeI32Const)
		bb.s(1) // off 13 live value
		bb.op(wasm.OpcodeI32Const)
		bb.s(0)                                  // off 15 live address
		liveStore := bb.op(wasm.OpcodeI32Store8) // off 17
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeEnd) // off 20 function end

		if deadStore != 9 || liveStore != 17 {
			t.Fatalf("test layout changed: dead=%d live=%d (want 9,17)", deadStore, liveStore)
		}

		m := moduleWith(1,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, nil)
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		dead := requireAccess(t, rep, 0, 9)
		if dead.Status != analysis.StatusUnreachable {
			t.Errorf("dead store status = %s, want unreachable; record=%+v", dead.Status, dead)
		}
		assertAccess(t, requireAccess(t, rep, 0, 17), analysis.AccessWrite, 1, 0, 0, analysis.StatusSafe)
	})
}

// ---------------------------------------------------------------------------
// TestMemoryLoops: fixpoint counted loops, guard thresholds at 65536 and
// 1073741824, wide offset inside a loop, unknown-guard widening, and the
// independent finite-interpreter cross-check.
// ---------------------------------------------------------------------------

func TestMemoryLoops(t *testing.T) {
	i32t := wasm.ValueTypeI32

	t.Run("counted_loop_b8_envelope", func(t *testing.T) {
		body := countedLoopBody(8, wasm.OpcodeI32Store8, 0)
		m := moduleWith(1,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{LocalTypes: []wasm.ValueType{i32t}, Body: body}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, nil)
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		// Store opcode is the literal Body offset 10.
		assertAccess(t, requireAccess(t, rep, 0, 10), analysis.AccessWrite, 1, 0, 7, analysis.StatusSafe)
	})

	t.Run("finite_interpreter_crosscheck_b4_b8", func(t *testing.T) {
		for _, B := range []uint32{4, 8} {
			body := countedLoopBody(B, wasm.OpcodeI32Store8, 0)
			m := moduleWith(1,
				[]*wasm.FunctionType{funcType(nil, nil)},
				[]uint32{0},
				[]*wasm.Code{{LocalTypes: []wasm.ValueType{i32t}, Body: body}})
			m2 := roundTripModule(t, m)
			rep := analyzeOK(t, m2, 0, nil)
			a := requireAccess(t, rep, 0, 10)
			if a.AddrLo != 0 || a.AddrHi != uint64(B-1) {
				t.Fatalf("B=%d analyzer envelope [%d,%d], want [0,%d]", B, a.AddrLo, a.AddrHi, B-1)
			}
			// Independent concrete execution of the real round-tripped bytes.
			got := mustMiniAddrs(t, m2.CodeSection[0].Body, 1)
			want := make([]uint64, B)
			for i := uint32(0); i < B; i++ {
				want[i] = uint64(i)
			}
			if len(got) != len(want) {
				t.Fatalf("B=%d finite interpreter saw %d stores %v, want %v", B, len(got), got, want)
			}
			for i := range want {
				if got[i] != want[i] {
					t.Fatalf("B=%d finite addresses = %v, want %v", B, got, want)
				}
			}
			for _, addr := range got {
				if addr < a.AddrLo || addr > a.AddrHi {
					t.Fatalf("B=%d concrete address %d outside analyzer envelope [%d,%d]", B, addr, a.AddrLo, a.AddrHi)
				}
			}
		}
	})

	t.Run("counted_loop_b65536_exact_page_end_is_safe", func(t *testing.T) {
		// B = 65536, store8 at i in [0,65535], memory = 1 page (65536 bytes).
		// The widest byte ends exactly at the declared memory end -> safe.
		body := countedLoopBody(65536, wasm.OpcodeI32Store8, 0)
		m := moduleWith(1,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{LocalTypes: []wasm.ValueType{i32t}, Body: body}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, nil)
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		assertAccess(t, requireAccess(t, rep, 0, 10), analysis.AccessWrite, 1, 0, 65535, analysis.StatusSafe)
	})

	t.Run("counted_loop_b1073741824_65536_pages_no_allocation", func(t *testing.T) {
		// B = 2^30 with i32.store (width 4); the module declares 65536 pages
		// (2^32 bytes = 4 GiB). Analysis must derive [0, 2^30-1] without
		// enumerating B iterations or allocating the memory.
		const B = uint32(1073741824)
		body := countedLoopBody(B, wasm.OpcodeI32Store, 0)
		m := moduleWith(65536,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{LocalTypes: []wasm.ValueType{i32t}, Body: body}})
		m2 := roundTripModule(t, m)
		if m2.MemorySection.Min != 65536 {
			t.Fatalf("round trip lost memory min: %d", m2.MemorySection.Min)
		}
		rep := analyzeOK(t, m2, 0, nil)
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		assertAccess(t, requireAccess(t, rep, 0, 10), analysis.AccessWrite, 4, 0, uint64(B-1), analysis.StatusSafe)
	})

	t.Run("loop_offset_wide_add_may_trap", func(t *testing.T) {
		// B=8 store8 with memarg offset 65530: start envelope [65530,65537],
		// widest end 65538 > 65536 -> may_trap; offset is not truncated.
		body := countedLoopBody(8, wasm.OpcodeI32Store8, 65530)
		m := moduleWith(1,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{LocalTypes: []wasm.ValueType{i32t}, Body: body}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, nil)
		assertAccess(t, requireAccess(t, rep, 0, 10), analysis.AccessWrite, 1, 65530, 65537, analysis.StatusMayTrap)
	})

	t.Run("unknown_guard_widens_to_full_envelope", func(t *testing.T) {
		// Counter i increments every round; the backedge guard is an arbitrary
		// loaded i32, so no constant threshold exists. The fixpoint must
		// widen i to the full uint32 envelope instead of iterating forever.
		var bb bodyBuilder
		bb.op(wasm.OpcodeI32Const)
		bb.s(0)
		bb.op(wasm.OpcodeLocalSet)
		bb.index(0)
		bb.op(wasm.OpcodeLoop)
		bb.raw(0x40)
		// store8 at i (record offset 10)
		bb.op(wasm.OpcodeI32Const)
		bb.s(0)
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0)
		storeOff := bb.op(wasm.OpcodeI32Store8)
		bb.memarg(0, 0)
		// i = i + 1
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0)
		bb.op(wasm.OpcodeI32Const)
		bb.s(1)
		bb.op(wasm.OpcodeI32Add)
		bb.op(wasm.OpcodeLocalSet)
		bb.index(0)
		// arbitrary guard: i32.load8_u at 0 -> conservative arbitrary i32
		bb.op(wasm.OpcodeI32Const)
		bb.s(0)
		loadOff := bb.op(wasm.OpcodeI32Load8U)
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeBrIf)
		bb.index(0)
		bb.op(wasm.OpcodeEnd)
		bb.op(wasm.OpcodeEnd)

		if storeOff != 10 || loadOff != 22 {
			t.Fatalf("layout changed: store=%d load=%d (want 10,22)", storeOff, loadOff)
		}
		m := moduleWith(1,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{LocalTypes: []wasm.ValueType{i32t}, Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, nil)
		if !rep.Complete {
			t.Fatalf("expected complete report (load is modeled), got notes %+v", rep.Unsupported)
		}
		assertAccess(t, requireAccess(t, rep, 0, 10), analysis.AccessWrite, 1, 0, mathMaxU32(), analysis.StatusMayTrap)
		// The guard load itself is at constant address 0 and is safe.
		assertAccess(t, requireAccess(t, rep, 0, 22), analysis.AccessRead, 1, 0, 0, analysis.StatusSafe)
	})

	t.Run("code_after_loop_uses_exit_state", func(t *testing.T) {
		// B=8 counted loop with a store at i inside (offset 10), followed by
		// another store at i AFTER the loop. The loop exits with i == B (the
		// false edge of i+1 < 8), so the post-loop store is at [8,8] and must
		// be analyzed as reachable, not dropped/unreachable.
		var bb bodyBuilder
		bb.op(wasm.OpcodeI32Const)
		bb.s(0)
		bb.op(wasm.OpcodeLocalSet)
		bb.index(0)
		bb.op(wasm.OpcodeLoop)
		bb.raw(0x40)
		bb.op(wasm.OpcodeI32Const) // loop store value
		bb.s(0)
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0)
		loopStore := bb.op(wasm.OpcodeI32Store8) // off 10
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0)
		bb.op(wasm.OpcodeI32Const)
		bb.s(1)
		bb.op(wasm.OpcodeI32Add)
		bb.op(wasm.OpcodeLocalTee)
		bb.index(0)
		bb.op(wasm.OpcodeI32Const)
		bb.s(8)
		bb.op(wasm.OpcodeI32LtU)
		bb.op(wasm.OpcodeBrIf)
		bb.index(0)
		bb.op(wasm.OpcodeEnd)      // loop end (off 25)
		bb.op(wasm.OpcodeI32Const) // post store value (off 26)
		bb.s(0)
		bb.op(wasm.OpcodeLocalGet) // off 28
		bb.index(0)
		postStore := bb.op(wasm.OpcodeI32Store8) // off 30
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeEnd) // function end (off 33)
		if loopStore != 10 || postStore != 30 {
			t.Fatalf("layout changed: loopStore=%d postStore=%d (want 10,30)", loopStore, postStore)
		}
		m := moduleWith(1,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{LocalTypes: []wasm.ValueType{i32t}, Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, nil)
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		assertAccess(t, requireAccess(t, rep, 0, 10), analysis.AccessWrite, 1, 0, 7, analysis.StatusSafe)
		assertAccess(t, requireAccess(t, rep, 0, 30), analysis.AccessWrite, 1, 8, 8, analysis.StatusSafe)
	})
}

func mathMaxU32() uint64 { return uint64(^uint32(0)) }

// ---------------------------------------------------------------------------
// TestMemoryCalls: direct acyclic calls, per-site argument ranges, union of
// callee records across call sites, return-value flow, call chains, and
// uncalled functions being ignored.
// ---------------------------------------------------------------------------

func TestMemoryCalls(t *testing.T) {
	i32t := wasm.ValueTypeI32

	t.Run("same_callee_two_sites_union_envelope", func(t *testing.T) {
		// f1 = accessor(x: i32): store8 at x.
		// f0 = root (): call f1(0); call f1(70000).
		// The single callee record must carry the union [0,70000] and be
		// may_trap because 70000+1 > 65536; the safe first site must not
		// overwrite the unsafe second site.
		var callee bodyBuilder
		callee.op(wasm.OpcodeI32Const)
		callee.s(0) // stored value
		callee.op(wasm.OpcodeLocalGet)
		callee.index(0) // parameter x
		calleeStore := callee.op(wasm.OpcodeI32Store8)
		callee.memarg(0, 0)
		callee.op(wasm.OpcodeEnd)
		if calleeStore != 4 {
			t.Fatalf("callee store offset = %d want 4", calleeStore)
		}

		var root bodyBuilder
		root.op(wasm.OpcodeI32Const)
		root.s(0)
		root.op(wasm.OpcodeCall)
		root.u(1) // call f1
		root.op(wasm.OpcodeI32Const)
		root.s(70000)
		root.op(wasm.OpcodeCall)
		root.u(1)
		root.op(wasm.OpcodeEnd)

		types := []*wasm.FunctionType{
			funcType(nil, nil),                    // type 0: root () -> ()
			funcType([]wasm.ValueType{i32t}, nil), // type 1: accessor (i32) -> ()
		}
		m := moduleWith(1, types, []uint32{0, 1},
			[]*wasm.Code{{Body: root.bytes()}, {Body: callee.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, nil)
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		// Exactly one record for the shared callee static access.
		am := accessMap(rep)
		if len(rep.Accesses) != 1 {
			t.Fatalf("expected exactly 1 access record, got %d:\n%s", len(rep.Accesses), dumpReport(rep))
		}
		assertAccess(t, am[[2]int{1, 4}], analysis.AccessWrite, 1, 0, 70000, analysis.StatusMayTrap)
	})

	t.Run("callee_return_range_feeds_root_address", func(t *testing.T) {
		// f1 = add2(a: i32) -> i32: local.get a; i32.const 2; i32.add.
		// f0 = root (param p i32 in [0,10], one local slot1):
		//   local.get p; call f1; local.set 1;
		//   i32.const 0; local.get 1; i32.store8 0 0
		var callee bodyBuilder
		callee.op(wasm.OpcodeLocalGet)
		callee.index(0)
		callee.op(wasm.OpcodeI32Const)
		callee.s(2)
		callee.op(wasm.OpcodeI32Add)
		callee.op(wasm.OpcodeEnd)

		var root bodyBuilder
		root.op(wasm.OpcodeLocalGet)
		root.index(0)
		root.op(wasm.OpcodeCall)
		root.u(1) // f1
		root.op(wasm.OpcodeLocalSet)
		root.index(1) // root local slot 1
		root.op(wasm.OpcodeI32Const)
		root.s(0) // stored value
		root.op(wasm.OpcodeLocalGet)
		root.index(1)
		rootStore := root.op(wasm.OpcodeI32Store8)
		root.memarg(0, 0)
		root.op(wasm.OpcodeEnd)
		if rootStore != 10 {
			t.Fatalf("root store offset = %d want 10", rootStore)
		}

		types := []*wasm.FunctionType{
			funcType([]wasm.ValueType{i32t}, nil),                    // type 0: root (i32) -> ()
			funcType([]wasm.ValueType{i32t}, []wasm.ValueType{i32t}), // type 1: add2 (i32) -> (i32)
		}
		m := moduleWith(1, types, []uint32{0, 1},
			[]*wasm.Code{
				{LocalTypes: []wasm.ValueType{i32t}, Body: root.bytes()},
				{Body: callee.bytes()},
			})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, []analysis.U32Range{{Lo: 0, Hi: 10}})
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		assertAccess(t, requireAccess(t, rep, 0, 10), analysis.AccessWrite, 1, 2, 12, analysis.StatusSafe)
	})

	t.Run("acyclic_call_chain_propagates_range", func(t *testing.T) {
		// root f0 (p in [0,5]) -> mid f1(p) -> leaf f2(p) which stores at p.
		var leaf bodyBuilder
		leaf.op(wasm.OpcodeI32Const)
		leaf.s(0)
		leaf.op(wasm.OpcodeLocalGet)
		leaf.index(0)
		leafStore := leaf.op(wasm.OpcodeI32Store8)
		leaf.memarg(0, 0)
		leaf.op(wasm.OpcodeEnd)
		if leafStore != 4 {
			t.Fatalf("leaf store offset = %d want 4", leafStore)
		}

		var mid bodyBuilder
		mid.op(wasm.OpcodeLocalGet)
		mid.index(0)
		mid.op(wasm.OpcodeCall)
		mid.u(2) // leaf is function index 2
		mid.op(wasm.OpcodeEnd)

		var root bodyBuilder
		root.op(wasm.OpcodeLocalGet)
		root.index(0)
		root.op(wasm.OpcodeCall)
		root.u(1) // mid is function index 1
		root.op(wasm.OpcodeEnd)

		types := []*wasm.FunctionType{
			funcType([]wasm.ValueType{i32t}, nil),
			funcType([]wasm.ValueType{i32t}, nil),
			funcType([]wasm.ValueType{i32t}, nil),
		}
		m := moduleWith(1, types, []uint32{0, 1, 2},
			[]*wasm.Code{{Body: root.bytes()}, {Body: mid.bytes()}, {Body: leaf.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, []analysis.U32Range{{Lo: 0, Hi: 5}})
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		assertAccess(t, requireAccess(t, rep, 2, 4), analysis.AccessWrite, 1, 0, 5, analysis.StatusSafe)
		requireNoAccess(t, rep, 0, 0)
		requireNoAccess(t, rep, 1, 0)
	})

	t.Run("uncalled_function_is_ignored", func(t *testing.T) {
		var root bodyBuilder
		root.op(wasm.OpcodeEnd)

		var unused bodyBuilder
		unused.op(wasm.OpcodeI32Const)
		unused.s(0)
		unused.op(wasm.OpcodeI32Const)
		unused.s(0)
		unusedStore := unused.op(wasm.OpcodeI32Store8)
		unused.memarg(0, 0)
		unused.op(wasm.OpcodeEnd)
		if unusedStore != 4 {
			t.Fatalf("unused store offset = %d want 4", unusedStore)
		}

		types := []*wasm.FunctionType{funcType(nil, nil), funcType(nil, nil)}
		m := moduleWith(1, types, []uint32{0, 1},
			[]*wasm.Code{{Body: root.bytes()}, {Body: unused.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, nil)
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		if len(rep.Accesses) != 0 {
			t.Fatalf("uncalled function records must not appear, got:\n%s", dumpReport(rep))
		}
	})
}

// ---------------------------------------------------------------------------
// TestMemoryArithmetic: masks, modular constant wraparound, wide offset
// arithmetic, signed comparison guards and eqz/select/drop.
// ---------------------------------------------------------------------------

func TestMemoryArithmetic(t *testing.T) {
	i32t := wasm.ValueTypeI32

	t.Run("and_const_mask_tightens_envelope_to_page_boundary", func(t *testing.T) {
		// Root (param x i32 in [0, 2^32-1]), two i32 locals.
		//   x & 0xffff -> local1; store8 at local1  -> [0,65535], exact page end safe
		//   x & 0x0f   -> local2; store8 at local2  -> [0,15]
		var bb bodyBuilder
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0) // off 0
		bb.op(wasm.OpcodeI32Const)
		bb.s(0xffff)             // off 2, sleb ff ff 03
		bb.op(wasm.OpcodeI32And) // off 6
		bb.op(wasm.OpcodeLocalSet)
		bb.index(1) // off 7-8
		bb.op(wasm.OpcodeI32Const)
		bb.s(0) // off 9 value
		bb.op(wasm.OpcodeLocalGet)
		bb.index(1)                        // off 11
		m16 := bb.op(wasm.OpcodeI32Store8) // off 13
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0) // off 16
		bb.op(wasm.OpcodeI32Const)
		bb.s(0x0f)               // off 18 (single byte 0x0f)
		bb.op(wasm.OpcodeI32And) // off 20
		bb.op(wasm.OpcodeLocalSet)
		bb.index(2) // off 21-22
		bb.op(wasm.OpcodeI32Const)
		bb.s(0) // off 23
		bb.op(wasm.OpcodeLocalGet)
		bb.index(2)                       // off 25
		m4 := bb.op(wasm.OpcodeI32Store8) // off 27
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeEnd) // off 30

		if m16 != 13 || m4 != 27 {
			t.Fatalf("layout changed: m16=%d m4=%d (want 13,27)", m16, m4)
		}
		m := moduleWith(1,
			[]*wasm.FunctionType{funcType([]wasm.ValueType{i32t}, nil)},
			[]uint32{0},
			[]*wasm.Code{{LocalTypes: []wasm.ValueType{i32t, i32t}, Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, []analysis.U32Range{{Lo: 0, Hi: ^uint32(0)}})
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		assertAccess(t, requireAccess(t, rep, 0, 13), analysis.AccessWrite, 1, 0, 0xffff, analysis.StatusSafe)
		assertAccess(t, requireAccess(t, rep, 0, 27), analysis.AccessWrite, 1, 0, 0x0f, analysis.StatusSafe)
	})

	t.Run("exact_constant_wraparound_is_preserved", func(t *testing.T) {
		// Memory declares 65536 pages (2^32 bytes).
		// W1: 0xffffffff + 1 = 0 (mod 2^32)      -> store8 at 0, safe
		// W2: 0x7fffffff + 1 = 0x80000000        -> i32.store at 2^31, safe
		// W3: 0 - 1 = 0xffffffff                  -> store8 at 2^32-1, end exactly 2^32 safe
		var bb bodyBuilder

		bb.op(wasm.OpcodeI32Const)
		bb.s(0) // W1 stored value                      off 0-1
		bb.op(wasm.OpcodeI32Const)
		bb.s(-1) // 0xffffffff as signed sleb 7f         off 2 op, off 3 imm
		bb.op(wasm.OpcodeI32Const)
		bb.s(1)                           // off 4-5
		bb.op(wasm.OpcodeI32Add)          // off 6
		w1 := bb.op(wasm.OpcodeI32Store8) // off 7
		bb.memarg(0, 0)

		bb.op(wasm.OpcodeI32Const)
		bb.s(0) // W2 stored value                      off 10-11
		bb.op(wasm.OpcodeI32Const)
		bb.s(0x7fffffff) // off 12 op + 5 imm bytes
		bb.op(wasm.OpcodeI32Const)
		bb.s(1)                          // off 18-19
		bb.op(wasm.OpcodeI32Add)         // off 20
		w2 := bb.op(wasm.OpcodeI32Store) // off 21
		bb.memarg(0, 0)

		bb.op(wasm.OpcodeI32Const)
		bb.s(0) // W3 stored value                      off 24-25
		bb.op(wasm.OpcodeI32Const)
		bb.s(0) // left 0                               off 26-27
		bb.op(wasm.OpcodeI32Const)
		bb.s(1)                           // right 1                              off 28-29
		bb.op(wasm.OpcodeI32Sub)          // off 30
		w3 := bb.op(wasm.OpcodeI32Store8) // off 31
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeEnd) // off 34

		if w1 != 7 || w2 != 21 || w3 != 31 {
			t.Fatalf("layout changed: w1=%d w2=%d w3=%d (want 7,21,31)", w1, w2, w3)
		}
		m := moduleWith(65536,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, nil)
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		assertAccess(t, requireAccess(t, rep, 0, 7), analysis.AccessWrite, 1, 0, 0, analysis.StatusSafe)
		assertAccess(t, requireAccess(t, rep, 0, 21), analysis.AccessWrite, 4, 0x80000000, 0x80000000, analysis.StatusSafe)
		assertAccess(t, requireAccess(t, rep, 0, 31), analysis.AccessWrite, 1, 0xffffffff, 0xffffffff, analysis.StatusSafe)
	})

	t.Run("memarg_offset_added_in_wide_integer_no_rewrap", func(t *testing.T) {
		// address constant 5 + memarg offset 0xffffffff computed in uint64:
		// effective start = 4294967300 (0x100000004), not 4 after 32-bit wrap.
		var bb bodyBuilder
		bb.op(wasm.OpcodeI32Const)
		bb.s(0) // stored value
		bb.op(wasm.OpcodeI32Const)
		bb.s(5)                            // address
		off := bb.op(wasm.OpcodeI32Store8) // off 4
		bb.memarg(0, 0xffffffff)
		bb.op(wasm.OpcodeEnd)
		if off != 4 {
			t.Fatalf("store offset = %d want 4", off)
		}
		m := moduleWith(1,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, nil)
		wantLo := uint64(5) + uint64(0xffffffff)
		assertAccess(t, requireAccess(t, rep, 0, 4), analysis.AccessWrite, 1, wantLo, wantLo, analysis.StatusMayTrap)
	})

	t.Run("signed_comparison_guard_tightens_positive_range", func(t *testing.T) {
		// Root p in [0,1000]; if p <s 100 then store8 at p -> [0,99].
		var bb bodyBuilder
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0)
		bb.op(wasm.OpcodeI32Const)
		bb.s(100)                // sleb e4 00 (3 bytes)
		bb.op(wasm.OpcodeI32LtS) // off 5
		bb.op(wasm.OpcodeIf)     // off 6
		bb.raw(0x40)
		bb.op(wasm.OpcodeI32Const)
		bb.s(0) // value off 8
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0)                         // off 10
		sOff := bb.op(wasm.OpcodeI32Store8) // off 12
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeEnd) // off 15
		bb.op(wasm.OpcodeEnd) // off 16
		if sOff != 12 {
			t.Fatalf("store offset = %d want 12", sOff)
		}
		m := moduleWith(1,
			[]*wasm.FunctionType{funcType([]wasm.ValueType{i32t}, nil)},
			[]uint32{0},
			[]*wasm.Code{{Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, []analysis.U32Range{{Lo: 0, Hi: 1000}})
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		assertAccess(t, requireAccess(t, rep, 0, 12), analysis.AccessWrite, 1, 0, 99, analysis.StatusSafe)
	})

	t.Run("eqz_select_drop_are_modeled", func(t *testing.T) {
		// i32.const 0; i32.eqz; if <store8 at const 3> end;
		// i32.const 10; i32.const 20; i32.const 1; select; drop.
		var bb bodyBuilder
		bb.op(wasm.OpcodeI32Const)
		bb.s(0)
		bb.op(wasm.OpcodeI32Eqz) // off 2
		bb.op(wasm.OpcodeIf)     // off 3
		bb.raw(0x40)
		bb.op(wasm.OpcodeI32Const)
		bb.s(0) // value off 5
		bb.op(wasm.OpcodeI32Const)
		bb.s(3)                              // address off 7
		ezOff := bb.op(wasm.OpcodeI32Store8) // off 9
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeEnd) // off 12
		bb.op(wasm.OpcodeI32Const)
		bb.s(10) // off 13
		bb.op(wasm.OpcodeI32Const)
		bb.s(20) // off 15
		bb.op(wasm.OpcodeI32Const)
		bb.s(1)                  // off 17 (select condition)
		bb.op(wasm.OpcodeSelect) // off 19
		bb.op(wasm.OpcodeDrop)   // off 20
		bb.op(wasm.OpcodeEnd)    // off 21
		if ezOff != 9 {
			t.Fatalf("eqz store offset = %d want 9", ezOff)
		}
		m := moduleWith(1,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, nil)
		if !rep.Complete {
			t.Fatalf("expected complete report, got notes %+v", rep.Unsupported)
		}
		assertAccess(t, requireAccess(t, rep, 0, 9), analysis.AccessWrite, 1, 3, 3, analysis.StatusSafe)
	})
}

// ---------------------------------------------------------------------------
// TestMemoryIsolation: unsupported constructs mark incomplete with location
// notes and do not leak across analyses; reports own their data; malformed
// input returns nil,error instead of panicking; recursion is flagged.
// ---------------------------------------------------------------------------

func TestMemoryIsolation(t *testing.T) {
	i32t := wasm.ValueTypeI32

	t.Run("unsupported_memory_grow_then_clean_analysis_is_isolated", func(t *testing.T) {
		// U: two supported stores around a memory.grow (unsupported).
		var u bodyBuilder
		u.op(wasm.OpcodeI32Const)
		u.s(0) // G1 value
		u.op(wasm.OpcodeI32Const)
		u.s(0)                           // G1 address
		g1 := u.op(wasm.OpcodeI32Store8) // off 4
		u.memarg(0, 0)
		u.op(wasm.OpcodeI32Const)
		u.s(1)                                 // grow delta
		growOff := u.op(wasm.OpcodeMemoryGrow) // off 9
		u.u(0)                                 // reserved memory index
		u.op(wasm.OpcodeDrop)                  // drop old size
		u.op(wasm.OpcodeI32Const)
		u.s(0) // G2 value
		u.op(wasm.OpcodeI32Const)
		u.s(1)                           // G2 address
		g2 := u.op(wasm.OpcodeI32Store8) // off 16
		u.memarg(0, 0)
		u.op(wasm.OpcodeEnd)
		if g1 != 4 || growOff != 9 || g2 != 16 {
			t.Fatalf("layout changed: g1=%d grow=%d g2=%d (want 4,9,16)", g1, growOff, g2)
		}
		um := moduleWith(1,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{Body: u.bytes()}})
		um2 := roundTripModule(t, um)

		repU := analyzeOK(t, um2, 0, nil)
		if repU.Complete {
			t.Fatalf("memory.grow module must be incomplete: %s", dumpReport(repU))
		}
		requireNote(t, repU, 0, 9, "memory.grow")
		assertAccess(t, requireAccess(t, repU, 0, 4), analysis.AccessWrite, 1, 0, 0, analysis.StatusSafe)
		assertAccess(t, requireAccess(t, repU, 0, 16), analysis.AccessWrite, 1, 1, 1, analysis.StatusSafe)

		// Re-analyze the same unsupported module: per-call state must not
		// accumulate duplicate notes or records.
		repU2 := analyzeOK(t, um2, 0, nil)
		if len(repU2.Unsupported) != 1 {
			t.Fatalf("second analysis produced %d notes (want 1): %+v", len(repU2.Unsupported), repU2.Unsupported)
		}
		if len(repU2.Accesses) != 2 {
			t.Fatalf("second analysis produced %d accesses (want 2)", len(repU2.Accesses))
		}

		// A subsequent clean analysis must be fully complete with no leakage.
		var c bodyBuilder
		c.op(wasm.OpcodeI32Const)
		c.s(0)
		c.op(wasm.OpcodeI32Const)
		c.s(0)
		cleanOff := c.op(wasm.OpcodeI32Store8) // off 4
		c.memarg(0, 0)
		c.op(wasm.OpcodeEnd)
		cm := moduleWith(1,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{Body: c.bytes()}})
		cm2 := roundTripModule(t, cm)
		repC := analyzeOK(t, cm2, 0, nil)
		if !repC.Complete || len(repC.Unsupported) != 0 {
			t.Fatalf("clean analysis after unsupported must be complete with no notes:\n%s", dumpReport(repC))
		}
		assertAccess(t, requireAccess(t, repC, 0, cleanOff), analysis.AccessWrite, 1, 0, 0, analysis.StatusSafe)
	})

	t.Run("report_owns_data_after_input_mutation", func(t *testing.T) {
		var bb bodyBuilder
		bb.op(wasm.OpcodeI32Const)
		bb.s(0) // value
		bb.op(wasm.OpcodeLocalGet)
		bb.index(0)                        // param p
		off := bb.op(wasm.OpcodeI32Store8) // off 4
		bb.memarg(0, 0)
		bb.op(wasm.OpcodeEnd)
		if off != 4 {
			t.Fatalf("store offset = %d want 4", off)
		}
		m := moduleWith(1,
			[]*wasm.FunctionType{funcType([]wasm.ValueType{i32t}, nil)},
			[]uint32{0},
			[]*wasm.Code{{Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		params := []analysis.U32Range{{Lo: 0, Hi: 10}}
		rep := analyzeOK(t, m2, 0, params)
		a := requireAccess(t, rep, 0, 4)
		assertAccess(t, a, analysis.AccessWrite, 1, 0, 10, analysis.StatusSafe)

		// Mutate everything the report could conceivably alias.
		params[0].Hi = 999
		m2.MemorySection.Min = 0
		m2.CodeSection[0].Body[0] = wasm.OpcodeNop

		// The stored report is unchanged even though the input module and the
		// caller's parameter slice are mutated afterwards.
		a2 := requireAccess(t, rep, 0, 4)
		assertAccess(t, a2, analysis.AccessWrite, 1, 0, 10, analysis.StatusSafe)
		if !rep.Complete {
			t.Fatalf("report completeness changed after module mutation")
		}
		if len(rep.Accesses) != 1 || rep.Accesses[0].BodyOffset != 4 {
			t.Fatalf("report slice was aliased/mutated: %+v", rep.Accesses)
		}
	})

	t.Run("recursive_direct_call_is_incomplete", func(t *testing.T) {
		var bb bodyBuilder
		bb.op(wasm.OpcodeI32Const)
		bb.s(0)
		bb.op(wasm.OpcodeI32Const)
		bb.s(0)
		gOff := bb.op(wasm.OpcodeI32Store8) // off 4
		bb.memarg(0, 0)
		callOff := bb.op(wasm.OpcodeCall) // off 7
		bb.u(0)                           // call self (function index 0)
		bb.op(wasm.OpcodeEnd)             // off 9
		if gOff != 4 || callOff != 7 {
			t.Fatalf("layout changed: g=%d call=%d (want 4,7)", gOff, callOff)
		}
		m := moduleWith(1,
			[]*wasm.FunctionType{funcType(nil, nil)},
			[]uint32{0},
			[]*wasm.Code{{Body: bb.bytes()}})
		m2 := roundTripModule(t, m)
		rep := analyzeOK(t, m2, 0, nil)
		if rep.Complete {
			t.Fatalf("recursive module must be incomplete:\n%s", dumpReport(rep))
		}
		requireNote(t, rep, 0, 7, "recursive")
		assertAccess(t, requireAccess(t, rep, 0, 4), analysis.AccessWrite, 1, 0, 0, analysis.StatusSafe)
	})

	t.Run("malformed_inputs_return_error_without_panic", func(t *testing.T) {
		validType := []*wasm.FunctionType{funcType(nil, nil)}
		validCode := []*wasm.Code{{Body: []byte{wasm.OpcodeEnd}}}

		cases := []struct {
			name   string
			m      *wasm.Module
			root   wasm.Index
			params []analysis.U32Range
		}{
			{
				name:   "nil module",
				m:      nil,
				root:   0,
				params: nil,
			},
			{
				name: "root index out of range",
				m:    moduleWith(1, validType, []uint32{0}, validCode),
				root: 5,
			},
			{
				name:   "parameter count mismatch",
				m:      moduleWith(1, validType, []uint32{0}, validCode),
				root:   0,
				params: []analysis.U32Range{{Lo: 0, Hi: 1}},
			},
			{
				name:   "Lo greater than Hi",
				m:      moduleWith(1, validType, []uint32{0}, validCode),
				root:   0,
				params: []analysis.U32Range{{Lo: 9, Hi: 1}},
			},
			{
				name: "truncated i32.const leb",
				m: moduleWith(1, validType, []uint32{0}, []*wasm.Code{
					{Body: []byte{wasm.OpcodeI32Const, 0x80}},
				}),
				root: 0,
			},
			{
				name: "illegal local index",
				m: moduleWith(1, validType, []uint32{0}, []*wasm.Code{
					{Body: []byte{wasm.OpcodeLocalGet, 5, wasm.OpcodeEnd}},
				}),
				root: 0,
			},
			{
				name: "branch depth out of range",
				m: moduleWith(1, validType, []uint32{0}, []*wasm.Code{
					{Body: []byte{wasm.OpcodeBrIf, 0, wasm.OpcodeEnd}},
				}),
				root: 0,
			},
			{
				name: "call index out of range",
				m: moduleWith(1, validType, []uint32{0}, []*wasm.Code{
					{Body: []byte{wasm.OpcodeCall, 9, wasm.OpcodeEnd}},
				}),
				root: 0,
			},
			{
				name: "stack underflow on drop",
				m: moduleWith(1, validType, []uint32{0}, []*wasm.Code{
					{Body: []byte{wasm.OpcodeDrop, wasm.OpcodeEnd}},
				}),
				root: 0,
			},
			{
				name: "missing memory section",
				m: &wasm.Module{
					TypeSection:     validType,
					FunctionSection: []uint32{0},
					CodeSection:     validCode,
				},
				root: 0,
			},
		}

		for _, tc := range cases {
			tc := tc
			t.Run(tc.name, func(t *testing.T) {
				defer func() {
					if r := recover(); r != nil {
						t.Fatalf("AnalyzeMemoryRanges panicked on malformed input: %v", r)
					}
				}()
				rep, err := analysis.AnalyzeMemoryRanges(tc.m, tc.root, tc.params)
				if err == nil {
					t.Fatalf("expected error for %s, got report:\n%s", tc.name, dumpReport(rep))
				}
				if rep != nil {
					t.Fatalf("expected nil report on error for %s, got %+v", tc.name, rep)
				}
			})
		}
	})
}
