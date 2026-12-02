package analysis

import (
	"fmt"
	"math"

	"github.com/tetratelabs/wabin/wasm"
)

// localRef identifies a local slot at a particular abstract-state version.
// Versions increment on every local.set/tee so a comparison result still on
// the stack can never be retroactively tightened onto a rewritten slot.
type localRef struct {
	slot int
	ver  uint64
}

// guard is the refinement constraint carried by a comparison result AV.
type guard struct {
	op       cmpOp
	leftLoc  *localRef
	rightLoc *localRef
	leftK    *uint32 // singleton constant of the left operand, if exact
	rightK   *uint32
}

type valueTag struct {
	src   *localRef // value is the current contents of this local at this version
	guard *guard    // value is a comparison result with its constraint
}

// av is an abstract i32 value: an unsigned interval plus optional provenance.
type av struct {
	iv  iv
	tag *valueTag
}

// aState is the abstract machine state at one point in a straight-line sequence.
type aState struct {
	locals []av
	vers   []uint64
	stack  []av
}

func (s *aState) copy() *aState {
	c := &aState{
		locals: make([]av, len(s.locals)),
		vers:   make([]uint64, len(s.vers)),
		stack:  make([]av, len(s.stack)),
	}
	copy(c.locals, s.locals) // tags are immutable and safely shared
	copy(c.vers, s.vers)
	copy(c.stack, s.stack)
	return c
}

func (s *aState) pop() (av, error) {
	if len(s.stack) == 0 {
		return av{}, fmt.Errorf("operand stack underflow")
	}
	v := s.stack[len(s.stack)-1]
	s.stack = s.stack[:len(s.stack)-1]
	return v, nil
}

func (s *aState) push(v av) { s.stack = append(s.stack, v) }

// frame is a lexical control label with the stack depth at its entry and the
// number of values a branch payload carries (results for block/if, parameters
// for loop; MVP only ever has 0 or 1 i32).
type frame struct {
	kind   byte
	header int
	base   int
	arity  int
	caps   *capSet
}

type outcomeKind int

const (
	outFall   outcomeKind = iota // sequence reached its boundary normally
	outBr                        // branch to outcome.frame
	outReturn                    // explicit return
	outDead                      // path terminates without a transfer (unreachable)
)

type outcome struct {
	kind  outcomeKind
	frame *frame
	st    *aState
}

// cap is a guard-derived widening threshold for one local slot.
type cap struct {
	slot  int
	upper bool
	v     uint32
}

type capSet struct {
	m map[int][]cap
}

func (c *capSet) add(caps []cap) {
	if len(caps) == 0 {
		return
	}
	if c.m == nil {
		c.m = map[int][]cap{}
	}
	for _, cp := range caps {
		c.m[cp.slot] = append(c.m[cp.slot], cp)
	}
}

type recKey struct {
	f   wasm.Index
	off int
}

type recAcc struct {
	f     wasm.Index
	off   int
	kind  AccessKind
	width int
	lo    uint64
	hi    uint64
	seen  bool
}

// engine owns all per-AnalyzeMemoryRanges state. Nothing here is package
// level, so two analyses never share constraints or records.
type engine struct {
	m       *wasm.Module
	memSize uint64

	parsed   map[wasm.Index]*parsedFunc
	recs     map[recKey]*recAcc
	notes    []UnsupportedNote
	noteSeen map[recKey]bool
	complete bool
	active   []wasm.Index
}

func newEngine(m *wasm.Module) *engine {
	return &engine{
		m:        m,
		memSize:  wasm.MemoryPagesToBytesNum(m.MemorySection.Min),
		parsed:   map[wasm.Index]*parsedFunc{},
		recs:     map[recKey]*recAcc{},
		noteSeen: map[recKey]bool{},
		complete: true,
	}
}

func (e *engine) addNote(f wasm.Index, off int, reason string) {
	k := recKey{f, off}
	if e.noteSeen[k] {
		return
	}
	e.noteSeen[k] = true
	e.notes = append(e.notes, UnsupportedNote{FunctionIndex: f, BodyOffset: off, Reason: reason})
	e.complete = false
}

func (e *engine) getParsed(f wasm.Index) (*parsedFunc, error) {
	if pf, ok := e.parsed[f]; ok {
		return pf, nil
	}
	code := e.m.CodeSection[f]
	if code == nil {
		return nil, fmt.Errorf("function %d: missing code body", f)
	}
	ft, err := resolveFunctionType(e.m, e.m.FunctionSection[f])
	if err != nil {
		return nil, fmt.Errorf("function %d: %w", f, err)
	}
	// The local index space starts with the function parameters and is
	// followed by the decoded Code.LocalTypes slots.
	totalSlots := len(ft.Params) + len(code.LocalTypes)
	pf, err := parseBody(f, code.Body, totalSlots, e.m.FunctionSection[f], e.m.TypeSection)
	if err != nil {
		return nil, err
	}
	// Non-i32 locals are outside the stated module contract; flag the body
	// once but keep analyzing with interval slots.
	for i, vt := range code.LocalTypes {
		if vt != wasm.ValueTypeI32 {
			e.addNote(f, 0, fmt.Sprintf("local slot %d has non-i32 type 0x%02x", i, vt))
			break
		}
	}
	e.parsed[f] = pf
	return pf, nil
}

func (e *engine) initialState(ft *wasm.FunctionType, args []U32Range, nLocals int) *aState {
	total := len(ft.Params) + nLocals
	st := &aState{
		locals: make([]av, total),
		vers:   make([]uint64, total),
	}
	for i, r := range args {
		st.locals[i] = av{iv: ivRange(r)}
	}
	for i := len(ft.Params); i < total; i++ {
		// Ordinary locals start at zero.
		st.locals[i] = av{iv: ivConst(0)}
	}
	return st
}

// analyzeRoot runs the root function and ensures every static memory
// instruction in it has a record (unobserved ones become unreachable).
func (e *engine) analyzeRoot(root wasm.Index, ft *wasm.FunctionType, args []U32Range) error {
	pf, err := e.getParsed(root)
	if err != nil {
		return err
	}
	code := e.m.CodeSection[root]
	st := e.initialState(ft, args, len(code.LocalTypes))
	e.active = append(e.active, root)
	outs, err := e.evalRange(pf, 0, len(pf.ins), st, nil, root)
	e.active = e.active[:len(e.active)-1]
	if err != nil {
		return err
	}
	_ = outs // root return value is not part of the report API
	e.collectMissing(pf)
	return nil
}

// runFunction analyzes one defined function with the given actual argument
// ranges and returns its (merged) i32 result envelope.
func (e *engine) runFunction(f wasm.Index, ft *wasm.FunctionType, args []U32Range) (av, error) {
	pf, err := e.getParsed(f)
	if err != nil {
		return av{}, err
	}
	code := e.m.CodeSection[f]
	st := e.initialState(ft, args, len(code.LocalTypes))
	e.active = append(e.active, f)
	outs, err := e.evalRange(pf, 0, len(pf.ins), st, nil, f)
	e.active = e.active[:len(e.active)-1]
	if err != nil {
		return av{}, err
	}
	e.collectMissing(pf)

	if len(ft.Results) != 1 {
		return av{}, nil
	}
	var merged iv
	have := false
	for _, o := range outs {
		if o.kind != outFall && o.kind != outReturn {
			continue
		}
		if len(o.st.stack) == 0 {
			continue
		}
		top := o.st.stack[len(o.st.stack)-1]
		if !have {
			merged = top.iv
			have = true
		} else {
			merged = ivJoin(merged, top.iv)
		}
	}
	if !have {
		// No terminal return value was abstracted; conservative arbitrary i32.
		merged = ivFull()
	}
	return av{iv: merged}, nil
}

// callFunction handles a direct call from caller at callOff. Recursion is
// detected on the active call stack and reported as incomplete; acyclic
// callees are analyzed fresh with the actual argument envelopes.
func (e *engine) callFunction(caller wasm.Index, callOff int, callee wasm.Index, ft *wasm.FunctionType, argAVs []av) (av, error) {
	for _, a := range e.active {
		if a == callee {
			e.addNote(caller, callOff, fmt.Sprintf("recursive direct call to function %d is not supported", callee))
			return av{iv: ivFull()}, nil
		}
	}
	args := make([]U32Range, len(argAVs))
	for i, a := range argAVs {
		args[i] = U32Range{Lo: a.iv.lo, Hi: a.iv.hi}
	}
	if len(ft.Params) != len(argAVs) {
		return av{}, fmt.Errorf("function %d offset %d: call to %d passes %d arguments but type expects %d", caller, callOff, callee, len(argAVs), len(ft.Params))
	}
	for _, vt := range ft.Params {
		if vt != wasm.ValueTypeI32 {
			e.addNote(caller, callOff, fmt.Sprintf("callee %d has non-i32 parameter type 0x%02x", callee, vt))
			break
		}
	}
	for _, vt := range ft.Results {
		if vt != wasm.ValueTypeI32 {
			e.addNote(caller, callOff, fmt.Sprintf("callee %d has non-i32 result type 0x%02x", callee, vt))
			break
		}
	}
	if len(ft.Results) > 1 {
		e.addNote(caller, callOff, fmt.Sprintf("callee %d returns %d values; at most one is supported", callee, len(ft.Results)))
	}
	return e.runFunction(callee, ft, args)
}

// collectMissing emits unreachable records for memory instructions that the
// abstract execution never observed in this function.
func (e *engine) collectMissing(pf *parsedFunc) {
	for _, in := range pf.ins {
		if in.width == 0 {
			continue
		}
		k := recKey{f: pf.fidx, off: in.off}
		if e.recs[k] != nil {
			continue
		}
		kind := AccessRead
		if in.write {
			kind = AccessWrite
		}
		// Universal conservative envelope for an i32 address (any u32 bit
		// pattern) plus the known static offset, computed in uint64.
		e.recs[k] = &recAcc{
			f:     pf.fidx,
			off:   in.off,
			kind:  kind,
			width: in.width,
			lo:    uint64(in.memOffset),
			hi:    uint64(in.memOffset) + math.MaxUint32,
			seen:  false,
		}
	}
}

// evalRange executes instructions pf.ins[lo:hi] with the given state and
// enclosing label frames. It returns all transfer outcomes encountered along
// explored paths. The state is mutated along a single straight path; forks
// copy before diverging.
func (e *engine) evalRange(pf *parsedFunc, lo, hi int, st *aState, frames []*frame, fidx wasm.Index) ([]outcome, error) {
	var outs []outcome
	pc := lo
	for pc < hi {
		in := pf.ins[pc]

		if in.unsupportedReason != "" {
			e.addNote(fidx, in.off, in.unsupportedReason)
		}

		// Every decoded memory instruction is recorded with its real width
		// and the wide address envelope; modeled i32 ops additionally get the
		// conservative arbitrary-i32 load result.
		if in.width != 0 {
			if err := e.observeMemory(fidx, in, st); err != nil {
				return nil, err
			}
			pc++
			continue
		}

		switch in.op {
		case wasm.OpcodeNop:
			pc++

		case wasm.OpcodeEnd, wasm.OpcodeElse:
			// Boundary opcode: the caller's range normally excludes these.
			// The function body's final End is processed here as completion.
			return append(outs, outcome{kind: outFall, st: st}), nil

		case wasm.OpcodeUnreachable:
			return append(outs, outcome{kind: outDead, st: st}), nil

		case wasm.OpcodeI32Const:
			st.push(av{iv: ivConst(uint32(in.i32v))})
			pc++

		case wasm.OpcodeLocalGet:
			slot := int(in.u)
			st.push(av{
				iv:  st.locals[slot].iv,
				tag: &valueTag{src: &localRef{slot: slot, ver: st.vers[slot]}},
			})
			pc++

		case wasm.OpcodeLocalSet:
			v, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: local.set: %w", fidx, in.off, err)
			}
			slot := int(in.u)
			st.locals[slot] = av{iv: v.iv}
			st.vers[slot]++
			pc++

		case wasm.OpcodeLocalTee:
			v, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: local.tee: %w", fidx, in.off, err)
			}
			slot := int(in.u)
			st.locals[slot] = av{iv: v.iv}
			st.vers[slot]++
			st.push(av{iv: v.iv, tag: &valueTag{src: &localRef{slot: slot, ver: st.vers[slot]}}})
			pc++

		case wasm.OpcodeDrop:
			if _, err := st.pop(); err != nil {
				return nil, fmt.Errorf("function %d offset %d: drop: %w", fidx, in.off, err)
			}
			pc++

		case wasm.OpcodeSelect, wasm.OpcodeTypedSelect:
			cond, err := st.pop()
			_ = cond // selection is approximated by the envelope join
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: select condition: %w", fidx, in.off, err)
			}
			v2, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: select value: %w", fidx, in.off, err)
			}
			v1, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: select value: %w", fidx, in.off, err)
			}
			st.push(av{iv: ivJoin(v1.iv, v2.iv)})
			pc++

		case wasm.OpcodeI32Eqz:
			a, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: eqz: %w", fidx, in.off, err)
			}
			st.push(e.makeCmp(cmpEq, a, av{iv: ivConst(0)}))
			pc++

		case wasm.OpcodeI32Eq, wasm.OpcodeI32Ne, wasm.OpcodeI32LtS, wasm.OpcodeI32LtU,
			wasm.OpcodeI32GtS, wasm.OpcodeI32GtU, wasm.OpcodeI32LeS, wasm.OpcodeI32LeU:
			b, err := st.pop() // right operand is on top
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: comparison right operand: %w", fidx, in.off, err)
			}
			a, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: comparison left operand: %w", fidx, in.off, err)
			}
			st.push(e.makeCmp(mapCmpOp(in.op), a, b))
			pc++

		case wasm.OpcodeI32Add:
			b, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: add: %w", fidx, in.off, err)
			}
			a, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: add: %w", fidx, in.off, err)
			}
			st.push(av{iv: ivAdd(a.iv, b.iv)})
			pc++

		case wasm.OpcodeI32Sub:
			b, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: sub: %w", fidx, in.off, err)
			}
			a, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: sub: %w", fidx, in.off, err)
			}
			st.push(av{iv: ivSub(a.iv, b.iv)})
			pc++

		case wasm.OpcodeI32And:
			b, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: and: %w", fidx, in.off, err)
			}
			a, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: and: %w", fidx, in.off, err)
			}
			st.push(av{iv: ivAnd(a.iv, b.iv)})
			pc++

		case wasm.OpcodeBlock:
			next, prop, err := e.execBlock(pf, pc, st, frames, fidx)
			if err != nil {
				return nil, err
			}
			outs = append(outs, prop...)
			if next == nil {
				return outs, nil
			}
			st = next
			pc = in.endAt + 1

		case wasm.OpcodeLoop:
			next, prop, err := e.execLoop(pf, pc, st, frames, fidx)
			if err != nil {
				return nil, err
			}
			outs = append(outs, prop...)
			if next == nil {
				return outs, nil
			}
			st = next
			pc = in.endAt + 1

		case wasm.OpcodeIf:
			next, prop, err := e.execIf(pf, pc, st, frames, fidx)
			if err != nil {
				return nil, err
			}
			outs = append(outs, prop...)
			if next == nil {
				return outs, nil
			}
			st = next
			pc = in.endAt + 1

		case wasm.OpcodeBr:
			target, err := resolveFrame(frames, int(in.u), fidx, in.off)
			if err != nil {
				return nil, err
			}
			tst := branchTransfer(target, st)
			return append(outs, outcome{kind: outBr, frame: target, st: tst}), nil

		case wasm.OpcodeBrIf:
			cond, err := st.pop()
			if err != nil {
				return nil, fmt.Errorf("function %d offset %d: br_if condition: %w", fidx, in.off, err)
			}
			falseSt, trueSt, trueCaps := e.conditionPaths(cond, st)
			if falseSt != nil {
				cont, err := e.evalRange(pf, pc+1, hi, falseSt, frames, fidx)
				if err != nil {
					return nil, err
				}
				outs = append(outs, cont...)
			}
			if trueSt != nil {
				target, err := resolveFrame(frames, int(in.u), fidx, in.off)
				if err != nil {
					return nil, err
				}
				tst := branchTransfer(target, trueSt)
				if target.kind == wasm.OpcodeLoop && target.caps != nil {
					target.caps.add(trueCaps)
				}
				outs = append(outs, outcome{kind: outBr, frame: target, st: tst})
			}
			return outs, nil

		case wasm.OpcodeBrTable:
			// Unsupported but decoded: consume the index and transfer to the
			// default target so record scanning stays coherent.
			if _, err := st.pop(); err != nil {
				return nil, fmt.Errorf("function %d offset %d: br_table index: %w", fidx, in.off, err)
			}
			target, err := resolveFrame(frames, int(in.def), fidx, in.off)
			if err != nil {
				return nil, err
			}
			tst := branchTransfer(target, st)
			return append(outs, outcome{kind: outBr, frame: target, st: tst}), nil

		case wasm.OpcodeReturn:
			return append(outs, outcome{kind: outReturn, st: st}), nil

		case wasm.OpcodeCall:
			ret, err := e.execCall(in, st, fidx)
			if err != nil {
				return nil, err
			}
			st.push(ret)
			pc++

		case wasm.OpcodeCallIndirect:
			if err := e.execCallIndirect(in, st, fidx); err != nil {
				return nil, err
			}
			pc++

		default:
			// Decoded but not modeled: keep the abstract stack shape coherent
			// with a conservative effect and an already-recorded note.
			if err := applyUnsupportedStack(in, st, fidx); err != nil {
				return nil, err
			}
			pc++
		}
	}
	// Reached the range boundary normally: the current state is the normal
	// completion of this sequence (the caller's construct closing End/Else is
	// excluded from the range). Nested-construct transfers already in outs
	// (branches to outer frames, returns) are propagated alongside it.
	return append(outs, outcome{kind: outFall, st: st}), nil
}

func mapCmpOp(op byte) cmpOp {
	switch op {
	case wasm.OpcodeI32Eq:
		return cmpEq
	case wasm.OpcodeI32Ne:
		return cmpNe
	case wasm.OpcodeI32LtS:
		return cmpLtS
	case wasm.OpcodeI32LtU:
		return cmpLtU
	case wasm.OpcodeI32GtS:
		return cmpGtS
	case wasm.OpcodeI32GtU:
		return cmpGtU
	case wasm.OpcodeI32LeS:
		return cmpLeS
	case wasm.OpcodeI32LeU:
		return cmpLeU
	}
	return cmpEq
}

// makeCmp builds the comparison result AV. The guard is attached even when the
// relation is currently constant so branch refinement and loop threshold
// collection can use the syntactic constant threshold on every pass.
func (e *engine) makeCmp(op cmpOp, a, b av) av {
	cls := classifyCmp(op, a.iv, b.iv)
	g := &guard{op: op}
	if a.tag != nil && a.tag.src != nil {
		g.leftLoc = a.tag.src
	}
	if b.tag != nil && b.tag.src != nil {
		g.rightLoc = b.tag.src
	}
	if k, ok := a.iv.isConst(); ok {
		k := k
		g.leftK = &k
	}
	if k, ok := b.iv.isConst(); ok {
		k := k
		g.rightK = &k
	}
	res := av{tag: &valueTag{guard: g}}
	switch cls {
	case cmpAlwaysTrue:
		res.iv = ivConst(1)
	case cmpAlwaysFalse:
		res.iv = ivConst(0)
	default:
		res.iv = iv{lo: 0, hi: 1}
	}
	return res
}

func resolveFrame(frames []*frame, depth int, fidx wasm.Index, off int) (*frame, error) {
	if depth < 0 || depth >= len(frames) {
		return nil, fmt.Errorf("function %d offset %d: branch depth %d out of range", fidx, off, depth)
	}
	return frames[len(frames)-1-depth], nil
}

// branchTransfer cuts the stack to the target label's entry depth and appends
// the label payload (top arity values), matching the real Wasm stack shape
// when branching across nested blocks.
func branchTransfer(f *frame, st *aState) *aState {
	ns := st.copy()
	arity := f.arity
	payload := []av(nil)
	if arity > 0 {
		start := len(ns.stack) - arity
		if start < 0 {
			start = 0
		}
		payload = append([]av(nil), ns.stack[start:]...)
	}
	base := f.base
	if base > len(ns.stack) {
		base = len(ns.stack)
	}
	kept := append([]av(nil), ns.stack[:base]...)
	ns.stack = append(kept, payload...)
	return ns
}

// observeMemory records one memory instruction's wide address envelope and
// pushes an arbitrary i32 for loads.
func (e *engine) observeMemory(f wasm.Index, in *instr, st *aState) error {
	addr, err := st.pop()
	if err != nil {
		return fmt.Errorf("function %d offset %d: memory %s address: %w", f, in.off, accessKind(in), err)
	}
	if in.write {
		if _, err := st.pop(); err != nil {
			return fmt.Errorf("function %d offset %d: memory store value: %w", f, in.off, err)
		}
	}
	k := recKey{f: f, off: in.off}
	acc := e.recs[k]
	if acc == nil {
		acc = &recAcc{f: f, off: in.off, kind: accessKind(in), width: in.width}
		e.recs[k] = acc
	}
	lo64 := uint64(addr.iv.lo) + uint64(in.memOffset)
	hi64 := uint64(addr.iv.hi) + uint64(in.memOffset)
	if !acc.seen {
		acc.lo, acc.hi, acc.seen = lo64, hi64, true
	} else {
		if lo64 < acc.lo {
			acc.lo = lo64
		}
		if hi64 > acc.hi {
			acc.hi = hi64
		}
	}
	if in.read {
		// Load results are deliberately treated as arbitrary i32.
		st.push(av{iv: ivFull()})
	}
	return nil
}

func accessKind(in *instr) AccessKind {
	if in.write {
		return AccessWrite
	}
	return AccessRead
}

// refineGuard applies g under polarity truth to a copy of st. Slots whose
// provenance version no longer matches (the local was rewritten after the
// comparison was produced) are left untouched. It returns the applied
// widening caps and false when the edge becomes infeasible.
func refineGuard(st *aState, g *guard, truth bool) (*aState, []cap, bool) {
	out := st.copy()
	var caps []cap
	feasible := true
	constrain := func(loc *localRef, k uint32, localIsLeft bool) {
		if loc == nil {
			return
		}
		if loc.slot < 0 || loc.slot >= len(out.vers) || out.vers[loc.slot] != loc.ver {
			// Stale comparison: do not tighten the new contents.
			return
		}
		sets := constraintSet(g.op, localIsLeft, k, truth)
		cur := out.locals[loc.slot].iv
		var merged iv
		any := false
		for _, s := range sets {
			if inter, ok := ivIntersect(cur, s); ok {
				if !any {
					merged, any = inter, true
				} else {
					merged = ivJoin(merged, inter)
				}
				if len(sets) == 1 {
					if s.lo == 0 {
						caps = append(caps, cap{slot: loc.slot, upper: true, v: s.hi})
					} else if s.hi == math.MaxUint32 {
						caps = append(caps, cap{slot: loc.slot, upper: false, v: s.lo})
					}
				}
			}
		}
		if !any {
			feasible = false
			return
		}
		out.locals[loc.slot] = av{iv: merged}
	}
	// The threshold is always the *other* operand's constant: when the left
	// side is the tracked local, the right side supplies k and vice versa.
	if g.leftLoc != nil && g.rightK != nil {
		constrain(g.leftLoc, *g.rightK, true)
	}
	if g.rightLoc != nil && g.leftK != nil {
		constrain(g.rightLoc, *g.leftK, false)
	}
	return out, caps, feasible
}

// conditionPaths splits a condition AV into the false (fallthrough) and true
// (taken/then) edge states. The input st has already had the condition popped.
func (e *engine) conditionPaths(cond av, st *aState) (falseSt, trueSt *aState, trueCaps []cap) {
	g := (*guard)(nil)
	if cond.tag != nil {
		g = cond.tag.guard
	}
	if c, ok := cond.iv.isConst(); ok {
		if c == 0 {
			if g != nil {
				s, _, ok := refineGuard(st, g, false)
				if ok {
					falseSt = s
				}
			} else {
				falseSt = st.copy()
			}
			return
		}
		if g != nil {
			s, caps, ok := refineGuard(st, g, true)
			if ok {
				trueSt, trueCaps = s, caps
			}
		} else {
			trueSt = st.copy()
		}
		return
	}
	// Non-constant boolean (or general i32 condition): explore both edges.
	if g != nil && cond.iv.lo == 0 && cond.iv.hi == 1 {
		if fs, _, ok := refineGuard(st, g, false); ok {
			falseSt = fs
		}
		if ts, caps, ok := refineGuard(st, g, true); ok {
			trueSt, trueCaps = ts, caps
		}
		return
	}
	falseSt = st.copy()
	trueSt = st.copy()
	return
}
