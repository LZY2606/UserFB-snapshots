package analysis

import (
	"fmt"
	"math"
	"sort"

	"github.com/tetratelabs/wabin/wasm"
)

// frameArity returns the branch/result arity of a block/loop/if label for
// the MVP blocktypes this analyzer supports: 0 for 0x40 (empty), 1 for 0x7f
// (i32). A positive blocktype is a TypeSection index whose result count is
// used when all results are i32.
func frameArity(e *engine, in *instr) int {
	switch in.bt {
	case -64: // 0x40 empty
		return 0
	case -1: // 0x7f i32
		return 1
	default:
		if in.bt >= 0 && int(in.bt) < len(e.m.TypeSection) && e.m.TypeSection[in.bt] != nil {
			ft := e.m.TypeSection[in.bt]
			if len(ft.Results) <= 1 {
				for _, vt := range ft.Results {
					if vt != wasm.ValueTypeI32 {
						return 0
					}
				}
				return len(ft.Results)
			}
		}
		return 0
	}
}

// mergeStates joins states at a control-flow join. Locals and stack values are
// merged by interval hull; provenance tags are dropped because a value at a
// join comes from multiple paths. Stack shape must match (validated code).
func mergeStates(a, b *aState) (*aState, error) {
	if a == nil {
		return b.copy(), nil
	}
	if b == nil {
		return a.copy(), nil
	}
	if len(a.locals) != len(b.locals) {
		return nil, fmt.Errorf("stack structure anomaly: local count mismatch at join (%d vs %d)", len(a.locals), len(b.locals))
	}
	if len(a.stack) != len(b.stack) {
		return nil, fmt.Errorf("stack structure anomaly: operand stack depth mismatch at join (%d vs %d)", len(a.stack), len(b.stack))
	}
	out := a.copy()
	for i := range out.locals {
		out.locals[i].iv = ivJoin(a.locals[i].iv, b.locals[i].iv)
		out.locals[i].tag = nil
		if b.vers[i] > out.vers[i] {
			out.vers[i] = b.vers[i]
		}
	}
	for i := range out.stack {
		out.stack[i].iv = ivJoin(a.stack[i].iv, b.stack[i].iv)
		out.stack[i].tag = nil
	}
	return out, nil
}

func stateEqual(a, b *aState) bool {
	if a == nil || b == nil {
		return a == b
	}
	if len(a.locals) != len(b.locals) || len(a.stack) != len(b.stack) {
		return false
	}
	for i := range a.locals {
		if !ivEqual(a.locals[i].iv, b.locals[i].iv) {
			return false
		}
	}
	for i := range a.stack {
		if !ivEqual(a.stack[i].iv, b.stack[i].iv) {
			return false
		}
	}
	return true
}

// collectCompletions partitions outcomes from a construct body into states
// that complete the construct (normal boundary fall or branch to its own
// frame) and outcomes that transfer to an outer frame / return.
func collectCompletions(outs []outcome, own *frame) (completions []*aState, propagated []outcome) {
	for _, o := range outs {
		switch o.kind {
		case outFall:
			completions = append(completions, o.st)
		case outBr:
			if o.frame == own {
				completions = append(completions, o.st)
			} else {
				propagated = append(propagated, o)
			}
		case outReturn:
			propagated = append(propagated, o)
		case outDead:
			// path is impossible/traps (unreachable opcode); contributes nothing
		}
	}
	return completions, propagated
}

func mergeAll(states []*aState) (*aState, error) {
	var merged *aState
	var err error
	for _, s := range states {
		merged, err = mergeStates(merged, s)
		if err != nil {
			return nil, err
		}
	}
	return merged, nil
}

// execBlock evaluates a block: its body with the block frame pushed, then
// merges all completions at the block end.
func (e *engine) execBlock(pf *parsedFunc, pc int, st *aState, frames []*frame, fidx wasm.Index) (*aState, []outcome, error) {
	in := pf.ins[pc]
	fr := &frame{kind: wasm.OpcodeBlock, header: pc, base: len(st.stack), arity: frameArity(e, in)}
	bodyFrames := append(append([]*frame{}, frames...), fr)
	outs, err := e.evalRange(pf, pc+1, in.endAt, st, bodyFrames, fidx)
	if err != nil {
		return nil, nil, err
	}
	completions, propagated := collectCompletions(outs, fr)
	merged, err := mergeAll(completions)
	if err != nil {
		return nil, nil, fmt.Errorf("function %d offset %d block join: %w", fidx, in.off, err)
	}
	return merged, propagated, nil
}

// execIf evaluates both arms with guard-refined states and merges them at
// the end. A constant condition prunes the dead arm (its memory instructions
// are later reported unreachable).
func (e *engine) execIf(pf *parsedFunc, pc int, st *aState, frames []*frame, fidx wasm.Index) (*aState, []outcome, error) {
	in := pf.ins[pc]
	cond, err := st.pop()
	if err != nil {
		return nil, nil, fmt.Errorf("function %d offset %d: if condition: %w", fidx, in.off, err)
	}
	fr := &frame{kind: wasm.OpcodeIf, header: pc, base: len(st.stack), arity: frameArity(e, in)}
	bodyFrames := append(append([]*frame{}, frames...), fr)

	falseSt, trueSt, trueCaps := e.conditionPaths(cond, st)
	_ = trueCaps // if conditions do not feed loop widening thresholds

	var allOuts []outcome

	// Then arm: [pc+1, elseAt or endAt).
	thenHi := in.endAt
	if in.elseAt != -1 {
		thenHi = in.elseAt
	}
	if trueSt != nil {
		outs, err := e.evalRange(pf, pc+1, thenHi, trueSt, bodyFrames, fidx)
		if err != nil {
			return nil, nil, err
		}
		allOuts = append(allOuts, outs...)
	}

	// Else arm or the implicit empty else (condition false skips the then).
	if in.elseAt != -1 {
		if falseSt != nil {
			outs, err := e.evalRange(pf, in.elseAt+1, in.endAt, falseSt, bodyFrames, fidx)
			if err != nil {
				return nil, nil, err
			}
			allOuts = append(allOuts, outs...)
		}
	} else if falseSt != nil {
		// No else: the false path completes the if with the base stack.
		allOuts = append(allOuts, outcome{kind: outFall, st: falseSt})
	}

	completions, propagated := collectCompletions(allOuts, fr)
	merged, err := mergeAll(completions)
	if err != nil {
		return nil, nil, fmt.Errorf("function %d offset %d if join: %w", fidx, in.off, err)
	}
	return merged, propagated, nil
}

// loopWarmup iterations use plain hull joins before widening kicks in. The
// loop is never unrolled up to a trip count; iteration stops at a fixpoint.
const loopWarmup = 2

// execLoop computes the loop-header fixpoint with threshold-aware widening
// for unstable bounds, then runs the body once more with the converged header
// to collect exit states and all records.
func (e *engine) execLoop(pf *parsedFunc, pc int, st *aState, frames []*frame, fidx wasm.Index) (*aState, []outcome, error) {
	in := pf.ins[pc]
	exitArity := frameArity(e, in) // values left on stack on normal end
	fr := &frame{
		kind:   wasm.OpcodeLoop,
		header: pc,
		base:   len(st.stack),
		arity:  0, // MVP loop branch payload is the loop parameters, which are empty
		caps:   &capSet{},
	}
	bodyFrames := append(append([]*frame{}, frames...), fr)
	bodyLo, bodyHi := pc+1, in.endAt

	header := st.copy()
	var propagated []outcome

	for iter := 0; ; iter++ {
		bodySt := header.copy()
		outs, err := e.evalRange(pf, bodyLo, bodyHi, bodySt, bodyFrames, fidx)
		if err != nil {
			return nil, nil, err
		}
		var backedges []*aState
		for _, o := range outs {
			if o.kind == outBr && o.frame == fr {
				backedges = append(backedges, o.st)
			} else if o.kind == outBr {
				propagated = append(propagated, o)
			} else if o.kind == outReturn {
				propagated = append(propagated, o)
			}
		}

		cand := header.copy()
		for _, b := range backedges {
			cand, err = mergeStates(cand, b)
			if err != nil {
				return nil, nil, fmt.Errorf("function %d offset %d loop backedge join: %w", fidx, in.off, err)
			}
		}
		if stateEqual(cand, header) {
			header = cand
			break
		}
		if iter < loopWarmup {
			header = cand
			continue
		}
		if iter > 32 {
			// Defensive sound cap: widen every local to the full envelope.
			header = fullWiden(cand)
			continue
		}
		header = widenHeader(header, cand, fr.caps)
	}

	// Final pass with the converged header: collect normal exits for the
	// loop's post-state and emit records under the stable invariant.
	finalSt := header.copy()
	outs, err := e.evalRange(pf, bodyLo, bodyHi, finalSt, bodyFrames, fidx)
	if err != nil {
		return nil, nil, err
	}
	var exits []*aState
	for _, o := range outs {
		switch o.kind {
		case outFall:
			exits = append(exits, o.st)
		case outBr:
			if o.frame == fr {
				// backedge from the final pass: already incorporated in header
			} else {
				propagated = append(propagated, o)
			}
		case outReturn:
			propagated = append(propagated, o)
		}
	}
	merged, err := mergeAll(exits)
	if err != nil {
		return nil, nil, fmt.Errorf("function %d offset %d loop exit join: %w", fidx, in.off, err)
	}
	_ = exitArity // stack shape is carried by the states; arity only documents intent
	return merged, propagated, nil
}

// widenHeader extends changed bounds outward. Growing upper bounds jump to
// the smallest guard-derived threshold that already covers the candidate
// bound (threshold widening); without such a threshold they jump to the full
// uint32 envelope. Downward growth jumps to 0. The result always covers cand,
// so the fixpoint remains a sound over-approximation.
func widenHeader(old, cand *aState, caps *capSet) *aState {
	w := cand.copy()
	for j := range w.locals {
		if j >= len(old.locals) {
			continue
		}
		if w.locals[j].iv.lo < old.locals[j].iv.lo {
			w.locals[j].iv.lo = 0
		}
		if w.locals[j].iv.hi > old.locals[j].iv.hi {
			chosen := uint32(math.MaxUint32)
			found := false
			if caps != nil {
				for _, c := range caps.m[j] {
					if c.upper && c.v >= w.locals[j].iv.hi && (!found || c.v < chosen) {
						chosen, found = c.v, true
					}
				}
			}
			if found {
				w.locals[j].iv.hi = chosen
			} else {
				w.locals[j].iv.hi = math.MaxUint32
			}
		}
	}
	return w
}

func fullWiden(cand *aState) *aState {
	w := cand.copy()
	for j := range w.locals {
		w.locals[j].iv = ivFull()
		w.locals[j].tag = nil
	}
	return w
}

func (e *engine) execCall(in *instr, st *aState, caller wasm.Index) (av, error) {
	callee := in.u
	if int(callee) >= len(e.m.FunctionSection) || int(callee) >= len(e.m.CodeSection) {
		return av{}, fmt.Errorf("function %d offset %d: call index %d out of defined function space (functions=%d)", caller, in.off, callee, len(e.m.FunctionSection))
	}
	ft, err := resolveFunctionType(e.m, e.m.FunctionSection[callee])
	if err != nil {
		return av{}, fmt.Errorf("function %d offset %d: call %d: %w", caller, in.off, callee, err)
	}
	nArgs := len(ft.Params)
	args := make([]av, nArgs)
	for i := nArgs - 1; i >= 0; i-- {
		v, err := st.pop()
		if err != nil {
			return av{}, fmt.Errorf("function %d offset %d: call %d argument %d: %w", caller, in.off, callee, i, err)
		}
		args[i] = v
	}
	return e.callFunction(caller, in.off, callee, ft, args)
}

// execCallIndirect conservatively consumes the type's arguments plus the
// table index and pushes an arbitrary i32 result. The instruction is already
// flagged incomplete.
func (e *engine) execCallIndirect(in *instr, st *aState, caller wasm.Index) error {
	ft, err := resolveFunctionType(e.m, in.u)
	if err != nil {
		return fmt.Errorf("function %d offset %d: call_indirect type %d: %w", caller, in.off, in.u, err)
	}
	nPop := len(ft.Params) + 1 // arguments + dynamic table index
	for i := 0; i < nPop; i++ {
		if _, err := st.pop(); err != nil {
			return fmt.Errorf("function %d offset %d: call_indirect stack: %w", caller, in.off, err)
		}
	}
	if len(ft.Results) == 1 {
		st.push(av{iv: ivFull()})
	}
	return nil
}

// applyUnsupportedStack keeps the abstract operand stack shape coherent for
// decoded-but-unmodeled instructions using their known arity. Results are
// arbitrary i32 envelopes; the location already carries an unsupported note.
func applyUnsupportedStack(in *instr, st *aState, fidx wasm.Index) error {
	popN, pushN := unsupportedArity(in)
	for i := 0; i < popN; i++ {
		if _, err := st.pop(); err != nil {
			return fmt.Errorf("function %d offset %d: unsupported opcode 0x%02x stack underflow: %w", fidx, in.off, in.op, err)
		}
	}
	for i := 0; i < pushN; i++ {
		st.push(av{iv: ivFull()})
	}
	return nil
}

func unsupportedArity(in *instr) (pop, push int) {
	op := in.op
	switch op {
	case wasm.OpcodeMemorySize, wasm.OpcodeGlobalGet, wasm.OpcodeRefNull, wasm.OpcodeRefFunc:
		return 0, 1
	case wasm.OpcodeMemoryGrow, wasm.OpcodeRefIsNull, wasm.OpcodeTableGet:
		return 1, 1
	case wasm.OpcodeGlobalSet:
		return 1, 0
	case wasm.OpcodeTableSet:
		return 2, 0
	case wasm.OpcodeTypedSelect:
		return 3, 1
	case wasm.OpcodeMiscPrefix:
		switch in.u2 {
		case 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07: // trunc_sat
			return 1, 1
		case 0x08, 0x0c: // memory.init / table.init
			return 3, 0
		case 0x09, 0x0d: // data.drop / elem.drop
			return 0, 0
		case 0x0a, 0x0e: // memory.copy / table.copy
			return 2, 0
		case 0x0b, 0x11: // memory.fill / table.fill
			return 3, 0
		case 0x0f: // table.grow
			return 2, 1
		case 0x10: // table.size
			return 0, 1
		}
		return 0, 0
	case wasm.OpcodeVecPrefix:
		switch {
		case in.u2 == 0x0c: // v128.const
			return 0, 1
		case in.u2 == 0x0d: // shuffle
			return 2, 1
		case in.u2 >= 0x15 && in.u2 <= 0x1a: // lane extract/replace
			if in.u2 >= 0x18 { // replace_lane variants take an extra value
				return 2, 1
			}
			return 1, 1
		default:
			return 1, 1 // conservative for SIMD arithmetic
		}
	}
	// Plain numeric opcodes: classify unary vs binary by opcode range.
	if op >= wasm.OpcodeI32Eqz && op <= wasm.OpcodeI32GeU {
		if op == wasm.OpcodeI32Eqz {
			return 1, 1
		}
		return 2, 1
	}
	if op >= wasm.OpcodeI64Eqz && op <= wasm.OpcodeI64GeU {
		if op == wasm.OpcodeI64Eqz {
			return 1, 1
		}
		return 2, 1
	}
	if (op >= wasm.OpcodeF32Eq && op <= wasm.OpcodeF64Ge) ||
		(op >= wasm.OpcodeI32Clz && op <= wasm.OpcodeI32Rotr) ||
		(op >= wasm.OpcodeI64Clz && op <= wasm.OpcodeI64Rotr) ||
		(op >= wasm.OpcodeF32Abs && op <= wasm.OpcodeF64Copysign) ||
		(op >= wasm.OpcodeI32WrapI64 && op <= wasm.OpcodeF64ReinterpretI64) ||
		(op >= wasm.OpcodeI32Extend8S && op <= wasm.OpcodeI64Extend32S) {
		return numericArity(op)
	}
	return 0, 0
}

// numericArity distinguishes unary numeric ops (clz/ctz/popcnt, abs/neg/...,
// conversions, reinterpret, sign extension) from binary ones.
func numericArity(op byte) (pop, push int) {
	unary := map[byte]bool{
		wasm.OpcodeI32Clz: true, wasm.OpcodeI32Ctz: true, wasm.OpcodeI32Popcnt: true,
		wasm.OpcodeI64Clz: true, wasm.OpcodeI64Ctz: true, wasm.OpcodeI64Popcnt: true,
		wasm.OpcodeF32Abs: true, wasm.OpcodeF32Neg: true, wasm.OpcodeF32Ceil: true,
		wasm.OpcodeF32Floor: true, wasm.OpcodeF32Trunc: true, wasm.OpcodeF32Nearest: true,
		wasm.OpcodeF32Sqrt: true,
		wasm.OpcodeF64Abs:  true, wasm.OpcodeF64Neg: true, wasm.OpcodeF64Ceil: true,
		wasm.OpcodeF64Floor: true, wasm.OpcodeF64Trunc: true, wasm.OpcodeF64Nearest: true,
		wasm.OpcodeF64Sqrt:      true,
		wasm.OpcodeI32WrapI64:   true,
		wasm.OpcodeI32TruncF32S: true, wasm.OpcodeI32TruncF32U: true,
		wasm.OpcodeI32TruncF64S: true, wasm.OpcodeI32TruncF64U: true,
		wasm.OpcodeI64ExtendI32S: true, wasm.OpcodeI64ExtendI32U: true,
		wasm.OpcodeI64TruncF32S: true, wasm.OpcodeI64TruncF32U: true,
		wasm.OpcodeI64TruncF64S: true, wasm.OpcodeI64TruncF64U: true,
		wasm.OpcodeF32ConvertI32S: true, wasm.OpcodeF32ConvertI32U: true,
		wasm.OpcodeF32ConvertI64S: true, wasm.OpcodeF32ConvertI64U: true,
		wasm.OpcodeF32DemoteF64:   true,
		wasm.OpcodeF64ConvertI32S: true, wasm.OpcodeF64ConvertI32U: true,
		wasm.OpcodeF64ConvertI64S: true, wasm.OpcodeF64ConvertI64U: true,
		wasm.OpcodeF64PromoteF32:     true,
		wasm.OpcodeI32ReinterpretF32: true, wasm.OpcodeI64ReinterpretF64: true,
		wasm.OpcodeF32ReinterpretI32: true, wasm.OpcodeF64ReinterpretI64: true,
		wasm.OpcodeI32Extend8S: true, wasm.OpcodeI32Extend16S: true,
		wasm.OpcodeI64Extend8S: true, wasm.OpcodeI64Extend16S: true, wasm.OpcodeI64Extend32S: true,
	}
	if unary[op] {
		return 1, 1
	}
	return 2, 1
}

// buildReport assembles the standalone, sorted report from accumulated
// observations and notes.
func (e *engine) buildReport(root wasm.Index) *RangeReport {
	keys := make([]recKey, 0, len(e.recs))
	for k := range e.recs {
		keys = append(keys, k)
	}
	sort.Slice(keys, func(i, j int) bool {
		if keys[i].f != keys[j].f {
			return keys[i].f < keys[j].f
		}
		return keys[i].off < keys[j].off
	})

	accesses := make([]MemoryAccess, 0, len(keys))
	for _, k := range keys {
		acc := e.recs[k]
		ma := MemoryAccess{
			FunctionIndex: acc.f,
			BodyOffset:    acc.off,
			Kind:          acc.kind,
			Width:         acc.width,
			AddrLo:        acc.lo,
			AddrHi:        acc.hi,
		}
		if !acc.seen {
			ma.Status = StatusUnreachable
		} else if acc.hi+uint64(acc.width) <= e.memSize {
			ma.Status = StatusSafe
		} else {
			ma.Status = StatusMayTrap
		}
		accesses = append(accesses, ma)
	}

	notes := make([]UnsupportedNote, len(e.notes))
	copy(notes, e.notes)
	sort.Slice(notes, func(i, j int) bool {
		if notes[i].FunctionIndex != notes[j].FunctionIndex {
			return notes[i].FunctionIndex < notes[j].FunctionIndex
		}
		return notes[i].BodyOffset < notes[j].BodyOffset
	})

	return &RangeReport{
		Accesses:    accesses,
		Complete:    e.complete,
		Unsupported: notes,
	}
}
