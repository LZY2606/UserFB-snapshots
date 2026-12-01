package interpreter

import (
	"context"
	"encoding/binary"
	"math"
	"math/bits"

	"github.com/tetratelabs/wazero/internal/wasm"
	"github.com/tetratelabs/wazero/internal/wasmruntime"
)

// This file implements the taint-tracking virtual machine used by the experimental
// memanalysis package. It is a second consumer of the interpreter's lowered
// unionOperation stream: the same compiler output drives both the plain
// interpreter loop (callNativeFunc) and this analysis loop. It is not a separate
// Wasm interpreter; it mirrors the interpreter's value stack and control flow
// while carrying provenance tags alongside every i32 value and linear-memory byte.

// AnalysisObject is the interpreter-level mirror of the memanalysis Object.
type AnalysisObject struct {
	ID         string
	Base, Size uint32
}

// AnalysisSource is the interpreter-level mirror of the memanalysis Source.
type AnalysisSource struct {
	ID     string
	Offset uint32
	Bytes  []byte
}

// AnalysisTarget binds a write instruction (function index and Body offset) to
// the object its author intended it to write.
type AnalysisTarget struct {
	Function uint32
	Offset   uint32
	Object   string
}

// AnalysisCall is one exported function invocation.
type AnalysisCall struct {
	Export string
	Args   []uint64
}

// AnalysisPlan is the validated, interpreter-level representation of a memanalysis Plan.
type AnalysisPlan struct {
	Objects []AnalysisObject
	Sources []AnalysisSource
	Targets []AnalysisTarget
	Calls   []AnalysisCall
}

// AnalysisOrigin is one provenance set attached to an address, length or value.
type AnalysisOrigin struct {
	Sources []string
	Writes  []uint64
}

// AnalysisWriteEvent is the interpreter-level representation of one executed write.
type AnalysisWriteEvent struct {
	ID            uint64
	Call          uint32
	Function      uint32
	Offset        uint32
	Opcode        uint32
	Target        string
	Dst           uint64
	Src           uint64
	Length        uint32
	HasSrc        bool
	Kind          string
	Committed     bool
	FirstInvalid  uint64
	HasInvalid    bool
	Side          string
	Victims       []string
	Address       AnalysisOrigin
	LengthOrigin  AnalysisOrigin
	Data          AnalysisOrigin
	SourceAddress AnalysisOrigin
	HasSourceAddr bool
}

// AnalysisCallResult records how one exported call ended.
type AnalysisCallResult struct {
	Call    uint32
	Export  string
	Status  string
	Results []uint32
	Trap    string
}

// AnalysisObjectSnapshot is the final byte snapshot of one declared object.
type AnalysisObjectSnapshot struct {
	ID    string
	Bytes []byte
}

// AnalysisReportData is everything the public memanalysis package turns into its Report.
type AnalysisReportData struct {
	Calls   []AnalysisCallResult
	Writes  []AnalysisWriteEvent
	Objects []AnalysisObjectSnapshot
}

// analysisTargetKey locates one write instruction inside a module.
type analysisTargetKey struct {
	function uint32
	offset   uint32
}

// tag is the provenance carried by one stack slot, global or memory byte.
// Both slices are kept sorted and de-duplicated.
type tag struct {
	sources []string
	writes  []uint64
}

// analysisState holds the mutable analysis state for one Analyze run. The
// interpreter engine holds a pointer to it while compiling and executing the
// single analyzed module.
type analysisState struct {
	plan *AnalysisPlan

	// targets maps every write instruction to its bound object.
	targets map[analysisTargetKey]string
	// objectsByID gives the declared interval for object boundary checks.
	objectsByID map[string]AnalysisObject
	// sortedObjectIDs is used for deterministic victim ordering.
	sortedObjectIDs []string

	// memTags has one tag per linear-memory byte and grows alongside the memory.
	memTags []tag
	// globalTags has one tag per module-global slot.
	globalTags []tag
	// stack is the provenance parallel of callEngine.stack.
	stack []tag

	events      []AnalysisWriteEvent
	nextEventID uint64
	currentCall uint32
}

// newAnalysisState builds the runtime state from a validated plan.
func newAnalysisState(plan *AnalysisPlan, objectIDs []string) *analysisState {
	targets := make(map[analysisTargetKey]string, len(plan.Targets))
	objects := make(map[string]AnalysisObject, len(plan.Objects))
	for _, t := range plan.Targets {
		targets[analysisTargetKey{t.Function, t.Offset}] = t.Object
	}
	for _, o := range plan.Objects {
		objects[o.ID] = o
	}
	return &analysisState{
		plan:            plan,
		targets:         targets,
		objectsByID:     objects,
		sortedObjectIDs: objectIDs,
		nextEventID:     1,
	}
}

// analysisStateOf returns the analysis state attached to a module engine, or
// nil for ordinary interpreter executions and test scaffolding that builds
// partial ModuleInstances without a full module engine.
func analysisStateOf(m *wasm.ModuleInstance) *analysisState {
	me, ok := m.Engine.(*moduleEngine)
	if !ok || me == nil || me.parentEngine == nil {
		return nil
	}
	return me.parentEngine.analysis
}

// runNativeFunc is the analysis counterpart of callEngine.callNativeFunc. The
// interpreter only reaches it for the top-level exported function: nested direct
// calls recurse through executeFunction without re-entering the call engine, so
// the caller's operand tags stay on a.stack. A trapped call leaves ce.stack
// empty (via recoverOnCall); resetting here also realigns the tag stack before
// the next exported call.
func (a *analysisState) runNativeFunc(ctx context.Context, m *wasm.ModuleInstance, f *function, ce *callEngine) {
	ft := f.funcType
	a.stack = a.stack[:0]
	for i := 0; i < ft.ParamNumInUint64; i++ {
		// Exported call arguments carry no provenance.
		a.pushTag(tag{})
	}
	a.executeFunction(ctx, m, ce, f, 0)
	// callEngine.call pops the results off ce.stack; drop their tags too so the
	// tag stack returns to the empty baseline.
	if n := ft.ResultNumInUint64; n > 0 {
		a.stack = a.stack[:len(a.stack)-n]
	}
}

// executeFunction runs one function body to completion. depth mirrors the
// interpreter call-frame ceiling. Nested direct calls recurse with depth+1.
func (a *analysisState) executeFunction(ctx context.Context, m *wasm.ModuleInstance, ce *callEngine, f *function, depth int) {
	if depth >= callStackCeiling {
		panic(wasmruntime.ErrRuntimeStackOverflow)
	}
	memoryInst := m.MemoryInstance
	functions := m.Engine.(*moduleEngine).functions
	compiled := f.parent
	body := compiled.body
	bodyOffset := compiled.source.CodeSection[compiled.index].BodyOffsetInCodeSection
	sourceOffsets := compiled.offsetsInWasmBinary

	pc := uint64(0)
	for pc < uint64(len(body)) {
		op := &body[pc]
		switch op.Kind {
		case operationKindBuiltinFunctionCheckExitCode:
			if err := m.FailIfClosed(); err != nil {
				panic(err)
			}
			if err := ctx.Err(); err != nil {
				panic(err)
			}
			pc++
		case operationKindUnreachable:
			panic(wasmruntime.ErrRuntimeUnreachable)
		case operationKindLabel:
			pc++
		case operationKindBr:
			pc = op.U1
			if pc == math.MaxUint64 {
				return
			}
		case operationKindBrIf:
			cond := ce.popValue()
			a.popTag() // control dependencies are not propagated
			if cond > 0 {
				ce.drop(op.U3)
				a.drop(inclusiveRangeFromU64(op.U3))
				pc = op.U1
			} else {
				pc = op.U2
			}
		case operationKindBrTable:
			idx := ce.popValue()
			a.popTag()
			defaultAt := uint64(len(op.Us))/2 - 1
			if idx > defaultAt {
				idx = defaultAt
			}
			idx *= 2
			ce.drop(op.Us[idx+1])
			a.drop(inclusiveRangeFromU64(op.Us[idx+1]))
			pc = op.Us[idx]
		case operationKindCall:
			a.executeFunction(ctx, m, ce, &functions[op.U1], depth+1)
			pc++
		case operationKindDrop:
			ce.drop(op.U1)
			a.drop(inclusiveRangeFromU64(op.U1))
			pc++
		case operationKindSelect:
			c := ce.popValue()
			a.popTag()
			v2 := ce.popValue()
			v2Tag := a.popTag()
			if c == 0 {
				_ = ce.popValue() // discard v1, keep v2 as the result
				a.popTag()
				ce.pushValue(v2)
				a.pushTag(v2Tag)
			}
			// Otherwise v1 (and its tag) remain as the selected value.
			pc++
		case operationKindPick:
			index := len(ce.stack) - 1 - int(op.U1)
			ce.pushValue(ce.stack[index])
			a.pushTag(a.stack[index])
			pc++
		case operationKindSet:
			index := len(ce.stack) - 1 - int(op.U1)
			ce.stack[index] = ce.popValue()
			a.stack[index] = a.popTag()
			pc++
		case operationKindGlobalGet:
			ce.pushValue(m.Globals[op.U1].Val)
			a.pushTag(a.globalTags[op.U1])
			pc++
		case operationKindGlobalSet:
			m.Globals[op.U1].Val = ce.popValue()
			a.globalTags[op.U1] = a.popTag()
			pc++
		case operationKindLoad:
			a.popTag() // address operand provenance is not carried into the loaded value
			offset := a.popMemoryOffset(ce, op)
			width := uint64(4)
			if unsignedType(op.B1) == unsignedTypeI64 {
				width = 8 // rejected by the i32-only validator, kept for completeness
			}
			if uint64(offset)+width > uint64(len(memoryInst.Buffer)) {
				panic(wasmruntime.ErrRuntimeOutOfBoundsMemoryAccess)
			}
			ce.pushValue(uint64(binary.LittleEndian.Uint32(memoryInst.Buffer[offset:])))
			a.pushTag(a.unionMemoryRange(uint64(offset), width))
			pc++
		case operationKindLoad8:
			a.popTag()
			offset := a.popMemoryOffset(ce, op)
			val, ok := memoryInst.ReadByte(offset)
			if !ok {
				panic(wasmruntime.ErrRuntimeOutOfBoundsMemoryAccess)
			}
			// Mirror the interpreter's sign extension for load8_s; load8_u zero-extends.
			if signedInt(op.B1) == signedInt32 {
				ce.pushValue(uint64(uint32(int8(val))))
			} else {
				ce.pushValue(uint64(val))
			}
			a.pushTag(a.unionMemoryRange(uint64(offset), 1))
			pc++
		case operationKindLoad16:
			a.popTag()
			offset := a.popMemoryOffset(ce, op)
			val, ok := memoryInst.ReadUint16Le(offset)
			if !ok {
				panic(wasmruntime.ErrRuntimeOutOfBoundsMemoryAccess)
			}
			// Mirror the interpreter's sign extension for load16_s; load16_u zero-extends.
			if signedInt(op.B1) == signedInt32 {
				ce.pushValue(uint64(uint32(int16(val))))
			} else {
				ce.pushValue(uint64(val))
			}
			a.pushTag(a.unionMemoryRange(uint64(offset), 2))
			pc++
		case operationKindStore, operationKindStore8, operationKindStore16:
			dataTag := a.popTag()
			val := ce.popValue()
			addrTag := a.popTag()
			addr := ce.popValue()
			width := storeWidth(op.Kind)
			dst := uint64(uint32(addr)) + op.U2
			bodyOff := uint32(sourceOffsets[pc] - bodyOffset)
			a.handleStore(m, funcIndexOf(compiled), bodyOff, op, dst, width, val, addrTag, dataTag)
			pc++
		case operationKindMemorySize:
			ce.pushValue(uint64(memoryInst.Pages()))
			a.pushTag(tag{})
			pc++
		case operationKindMemoryGrow:
			delta := uint32(ce.popValue())
			a.popTag()
			oldPages, ok := memoryInst.Grow(delta)
			if !ok {
				ce.pushValue(uint64(0xffffffff))
			} else {
				ce.pushValue(uint64(oldPages))
			}
			// Newly grown bytes have no provenance.
			if len(a.memTags) < len(memoryInst.Buffer) {
				a.memTags = append(a.memTags, make([]tag, len(memoryInst.Buffer)-len(a.memTags))...)
			}
			a.pushTag(tag{})
			pc++
		case operationKindConstI32:
			ce.pushValue(op.U1)
			a.pushTag(tag{})
			pc++
		case operationKindEqz:
			v := uint32(ce.popValue())
			t := a.popTag()
			if v == 0 {
				ce.pushValue(1)
			} else {
				ce.pushValue(0)
			}
			a.pushTag(t)
			pc++
		case operationKindClz:
			v := uint32(ce.popValue())
			t := a.popTag()
			ce.pushValue(uint64(bits.LeadingZeros32(v)))
			a.pushTag(t)
			pc++
		case operationKindCtz:
			v := uint32(ce.popValue())
			t := a.popTag()
			ce.pushValue(uint64(bits.TrailingZeros32(v)))
			a.pushTag(t)
			pc++
		case operationKindPopcnt:
			v := uint32(ce.popValue())
			t := a.popTag()
			ce.pushValue(uint64(bits.OnesCount32(v)))
			a.pushTag(t)
			pc++
		case operationKindEq, operationKindNe:
			right := uint32(ce.popValue())
			rightTag := a.popTag()
			left := uint32(ce.popValue())
			leftTag := a.popTag()
			var result bool
			if op.Kind == operationKindEq {
				result = left == right
			} else {
				result = left != right
			}
			if result {
				ce.pushValue(1)
			} else {
				ce.pushValue(0)
			}
			a.pushTag(unionTag(leftTag, rightTag))
			pc++
		case operationKindLt, operationKindGt, operationKindLe, operationKindGe:
			right := uint32(ce.popValue())
			rightTag := a.popTag()
			left := uint32(ce.popValue())
			leftTag := a.popTag()
			var result bool
			switch signedType(op.B1) {
			case signedTypeInt32:
				s1, s2 := int32(left), int32(right)
				switch op.Kind {
				case operationKindLt:
					result = s1 < s2
				case operationKindGt:
					result = s1 > s2
				case operationKindLe:
					result = s1 <= s2
				case operationKindGe:
					result = s1 >= s2
				}
			default: // signedUint32
				switch op.Kind {
				case operationKindLt:
					result = left < right
				case operationKindGt:
					result = left > right
				case operationKindLe:
					result = left <= right
				case operationKindGe:
					result = left >= right
				}
			}
			if result {
				ce.pushValue(1)
			} else {
				ce.pushValue(0)
			}
			a.pushTag(unionTag(leftTag, rightTag))
			pc++
		case operationKindAdd, operationKindSub, operationKindMul,
			operationKindAnd, operationKindOr, operationKindXor:
			right := uint32(ce.popValue())
			rightTag := a.popTag()
			left := uint32(ce.popValue())
			leftTag := a.popTag()
			var result uint32
			switch op.Kind {
			case operationKindAdd:
				result = left + right
			case operationKindSub:
				result = left - right
			case operationKindMul:
				result = left * right
			case operationKindAnd:
				result = left & right
			case operationKindOr:
				result = left | right
			case operationKindXor:
				result = left ^ right
			}
			ce.pushValue(uint64(result))
			a.pushTag(unionTag(leftTag, rightTag))
			pc++
		case operationKindDiv:
			right := uint32(ce.popValue())
			rightTag := a.popTag()
			left := uint32(ce.popValue())
			leftTag := a.popTag()
			if right == 0 {
				panic(wasmruntime.ErrRuntimeIntegerDivideByZero)
			}
			var result uint32
			if signedType(op.B1) == signedTypeInt32 {
				n, d := int32(left), int32(right)
				if n == math.MinInt32 && d == -1 {
					panic(wasmruntime.ErrRuntimeIntegerOverflow)
				}
				result = uint32(n / d)
			} else {
				result = left / right
			}
			ce.pushValue(uint64(result))
			a.pushTag(unionTag(leftTag, rightTag))
			pc++
		case operationKindRem:
			right := uint32(ce.popValue())
			rightTag := a.popTag()
			left := uint32(ce.popValue())
			leftTag := a.popTag()
			if right == 0 {
				panic(wasmruntime.ErrRuntimeIntegerDivideByZero)
			}
			var result uint32
			if signedInt(op.B1) == signedInt32 {
				result = uint32(int32(left) % int32(right))
			} else {
				result = left % right
			}
			ce.pushValue(uint64(result))
			a.pushTag(unionTag(leftTag, rightTag))
			pc++
		case operationKindShl:
			right := uint32(ce.popValue())
			rightTag := a.popTag()
			left := uint32(ce.popValue())
			leftTag := a.popTag()
			ce.pushValue(uint64(left << (right % 32)))
			a.pushTag(unionTag(leftTag, rightTag))
			pc++
		case operationKindShr:
			right := uint32(ce.popValue())
			rightTag := a.popTag()
			left := uint32(ce.popValue())
			leftTag := a.popTag()
			var result uint32
			if signedInt(op.B1) == signedInt32 {
				result = uint32(int32(left) >> (right % 32))
			} else {
				result = left >> (right % 32)
			}
			ce.pushValue(uint64(result))
			a.pushTag(unionTag(leftTag, rightTag))
			pc++
		case operationKindRotl:
			right := uint32(ce.popValue())
			rightTag := a.popTag()
			left := uint32(ce.popValue())
			leftTag := a.popTag()
			ce.pushValue(uint64(bits.RotateLeft32(left, int(right))))
			a.pushTag(unionTag(leftTag, rightTag))
			pc++
		case operationKindRotr:
			right := uint32(ce.popValue())
			rightTag := a.popTag()
			left := uint32(ce.popValue())
			leftTag := a.popTag()
			ce.pushValue(uint64(bits.RotateLeft32(left, -int(right))))
			a.pushTag(unionTag(leftTag, rightTag))
			pc++
		case operationKindMemoryCopy:
			nTag := a.popTag()
			n := uint32(ce.popValue())
			srcTag := a.popTag()
			src := uint32(ce.popValue())
			dstTag := a.popTag()
			dst := uint32(ce.popValue())
			bodyOff := uint32(sourceOffsets[pc] - bodyOffset)
			a.handleMemoryCopy(m, funcIndexOf(compiled), bodyOff, op,
				uint64(dst), uint64(src), uint64(n), dstTag, srcTag, nTag)
			pc++
		case operationKindMemoryFill:
			nTag := a.popTag()
			n := uint32(ce.popValue())
			valTag := a.popTag()
			val := byte(ce.popValue())
			dstTag := a.popTag()
			dst := uint32(ce.popValue())
			bodyOff := uint32(sourceOffsets[pc] - bodyOffset)
			a.handleMemoryFill(m, funcIndexOf(compiled), bodyOff, op,
				uint64(dst), uint64(n), val, dstTag, nTag, valTag)
			pc++
		default:
			// The pre-execution validator rejects every module containing an operation
			// outside the supported i32 set, including in dead code, so reaching another
			// kind here means the plan and the compiled code drifted apart.
			panic(wasmruntime.ErrRuntimeUnreachable)
		}
	}
}

// funcIndexOf returns the module-level function index of a compiled function.
func funcIndexOf(compiled *compiledFunction) uint32 {
	return compiled.index
}

// popMemoryOffset mirrors callEngine.popMemoryOffset without truncating the wide
// sum: the static offset carries no provenance, so callers consume the dynamic tag.
func (a *analysisState) popMemoryOffset(ce *callEngine, op *unionOperation) uint32 {
	offset := op.U2 + ce.popValue()
	if offset > math.MaxUint32 {
		panic(wasmruntime.ErrRuntimeOutOfBoundsMemoryAccess)
	}
	return uint32(offset)
}

// pushTag/popTag keep a.stack aligned with callEngine.stack.
func (a *analysisState) pushTag(t tag) { a.stack = append(a.stack, t) }

func (a *analysisState) popTag() tag {
	top := len(a.stack) - 1
	t := a.stack[top]
	a.stack = a.stack[:top]
	return t
}

// drop mirrors callEngine.drop for the encoded inclusive range.
func (a *analysisState) drop(r inclusiveRange) {
	if r.Start == -1 {
		return
	} else if r.Start == 0 {
		a.stack = a.stack[:int32(len(a.stack))-1-r.End]
		return
	}
	newStack := a.stack[:int32(len(a.stack))-1-r.End]
	newStack = append(newStack, a.stack[int32(len(a.stack))-r.Start:]...)
	a.stack = newStack
}

// unionMemoryRange merges the provenance of every byte actually read.
func (a *analysisState) unionMemoryRange(addr, width uint64) tag {
	var out tag
	end := addr + width
	for i := addr; i < end; i++ {
		out = unionTag(out, a.memTags[i])
	}
	return out
}

// handleStore records and commits one fixed-width store.
func (a *analysisState) handleStore(m *wasm.ModuleInstance, funcIndex uint32, bodyOffset uint32,
	op *unionOperation, dst uint64, width uint64, val uint64, addrTag, dataTag tag) {
	body := m.Source.CodeSection[funcIndex].Body
	key := analysisTargetKey{funcIndex, bodyOffset}
	event := AnalysisWriteEvent{
		ID:       a.nextEventID,
		Call:     a.currentCall,
		Function: funcIndex,
		Offset:   bodyOffset,
		Opcode:   writeOpcode(body, bodyOffset),
		Target:   a.targets[key],
		Victims:  []string{},
		Dst:      dst,
		Length:   uint32(width),
		Address:  originFromTag(addrTag),
		Data:     originFromTag(dataTag),
		// Fixed-width stores have no length provenance.
		LengthOrigin: AnalysisOrigin{Sources: []string{}, Writes: []uint64{}},
	}

	limit := uint64(len(m.MemoryInstance.Buffer))
	if dst > limit || dst+width > limit {
		a.finishOOB(&event, "destination", firstInvalid(dst, width, limit))
		return
	}
	if width > 0 && !a.withinObject(event.Target, dst, width) {
		event.Kind = "object-overflow"
		event.Committed = true
		event.HasInvalid = true
		event.Side = "destination"
		event.FirstInvalid = a.firstObjectInvalid(event.Target, dst, width)
	} else {
		event.Kind = "legal"
		event.Committed = true
	}

	// Commit the bytes with wazero's little-endian store semantics.
	buf := m.MemoryInstance.Buffer
	switch op.Kind {
	case operationKindStore8:
		buf[dst] = byte(val)
	case operationKindStore16:
		binary.LittleEndian.PutUint16(buf[dst:], uint16(val))
	default:
		binary.LittleEndian.PutUint32(buf[dst:], uint32(val))
	}
	written := tagForWrite(dataTag, event.ID)
	for i := uint64(0); i < width; i++ {
		a.memTags[dst+i] = written
	}
	event.Victims = a.victimsOf(event.Target, dst, width)
	a.appendEvent(event)
}

// handleMemoryCopy records and commits one memory.copy, keeping per-byte
// provenance via a pre-write snapshot so overlapping copies behave like memmove.
func (a *analysisState) handleMemoryCopy(m *wasm.ModuleInstance, funcIndex uint32, bodyOffset uint32,
	op *unionOperation, dst, src, n uint64, dstTag, srcTag, nTag tag) {
	body := m.Source.CodeSection[funcIndex].Body
	event := AnalysisWriteEvent{
		ID:            a.nextEventID,
		Call:          a.currentCall,
		Function:      funcIndex,
		Offset:        bodyOffset,
		Opcode:        writeOpcode(body, bodyOffset),
		Target:        a.targets[analysisTargetKey{funcIndex, bodyOffset}],
		Victims:       []string{},
		Dst:           dst,
		Src:           src,
		HasSrc:        true,
		Length:        uint32(n),
		Address:       originFromTag(dstTag),
		SourceAddress: originFromTag(srcTag),
		HasSourceAddr: true,
		LengthOrigin:  originFromTag(nTag),
		Data:          AnalysisOrigin{Sources: []string{}, Writes: []uint64{}},
	}

	limit := uint64(len(m.MemoryInstance.Buffer))
	srcInBounds := src <= limit && src+n <= limit
	// Destination is checked first when both intervals are out of bounds.
	if dst > limit || dst+n > limit {
		// The source interval is still read for provenance when it is in bounds.
		if srcInBounds && n > 0 {
			var dataOrigin tag
			for i := uint64(0); i < n; i++ {
				dataOrigin = unionTag(dataOrigin, a.memTags[src+i])
			}
			event.Data = originFromTag(dataOrigin)
		}
		a.finishOOB(&event, "destination", firstInvalid(dst, n, limit))
		return
	}
	if !srcInBounds {
		a.finishOOB(&event, "source", firstInvalid(src, n, limit))
		return
	}

	// Snapshot source provenance before touching the destination.
	snapshot := make([]tag, n)
	copy(snapshot, a.memTags[src:src+n])
	var dataOrigin tag
	for i := uint64(0); i < n; i++ {
		dataOrigin = unionTag(dataOrigin, snapshot[i])
	}
	event.Data = originFromTag(dataOrigin)

	if n > 0 && !a.withinObject(event.Target, dst, n) {
		event.Kind = "object-overflow"
		event.Committed = true
		event.HasInvalid = true
		event.Side = "destination"
		event.FirstInvalid = a.firstObjectInvalid(event.Target, dst, n)
	} else {
		event.Kind = "legal"
		event.Committed = true
	}

	buf := m.MemoryInstance.Buffer
	copy(buf[dst:dst+n], buf[src:src+n])
	for i := uint64(0); i < n; i++ {
		a.memTags[dst+i] = tagForWrite(snapshot[i], event.ID)
	}
	event.Victims = a.victimsOf(event.Target, dst, n)
	a.appendEvent(event)
}

// handleMemoryFill records and commits one memory.fill.
func (a *analysisState) handleMemoryFill(m *wasm.ModuleInstance, funcIndex uint32, bodyOffset uint32,
	op *unionOperation, dst, n uint64, val byte, dstTag, nTag, valTag tag) {
	body := m.Source.CodeSection[funcIndex].Body
	event := AnalysisWriteEvent{
		ID:           a.nextEventID,
		Call:         a.currentCall,
		Function:     funcIndex,
		Offset:       bodyOffset,
		Opcode:       writeOpcode(body, bodyOffset),
		Target:       a.targets[analysisTargetKey{funcIndex, bodyOffset}],
		Victims:      []string{},
		Dst:          dst,
		Length:       uint32(n),
		Address:      originFromTag(dstTag),
		LengthOrigin: originFromTag(nTag),
		Data:         originFromTag(valTag),
	}

	limit := uint64(len(m.MemoryInstance.Buffer))
	if dst > limit || dst+n > limit {
		a.finishOOB(&event, "destination", firstInvalid(dst, n, limit))
		return
	}
	if n > 0 && !a.withinObject(event.Target, dst, n) {
		event.Kind = "object-overflow"
		event.Committed = true
		event.HasInvalid = true
		event.Side = "destination"
		event.FirstInvalid = a.firstObjectInvalid(event.Target, dst, n)
	} else {
		event.Kind = "legal"
		event.Committed = true
	}

	buf := m.MemoryInstance.Buffer
	written := tagForWrite(valTag, event.ID)
	for i := uint64(0); i < n; i++ {
		buf[dst+i] = val
		a.memTags[dst+i] = written
	}
	event.Victims = a.victimsOf(event.Target, dst, n)
	a.appendEvent(event)
}

// finishOOB finalizes a linear-memory out-of-bounds event without writing any
// bytes, then re-raises the interpreter's trap so the current call terminates.
func (a *analysisState) finishOOB(event *AnalysisWriteEvent, side string, invalid uint64) {
	event.Kind = "linear-oob"
	event.Committed = false
	event.HasInvalid = true
	event.Side = side
	event.FirstInvalid = invalid
	if event.Address.Sources == nil {
		event.Address = AnalysisOrigin{Sources: []string{}, Writes: []uint64{}}
	}
	if event.LengthOrigin.Sources == nil {
		event.LengthOrigin = AnalysisOrigin{Sources: []string{}, Writes: []uint64{}}
	}
	if event.Data.Sources == nil {
		event.Data = AnalysisOrigin{Sources: []string{}, Writes: []uint64{}}
	}
	a.appendEvent(*event)
	panic(wasmruntime.ErrRuntimeOutOfBoundsMemoryAccess)
}

// appendEvent stores the event and advances the continuous event id counter.
func (a *analysisState) appendEvent(event AnalysisWriteEvent) {
	a.events = append(a.events, event)
	a.nextEventID++
}

// withinObject reports whether [addr, addr+n) is fully inside the bound object.
func (a *analysisState) withinObject(objectID string, addr, n uint64) bool {
	obj := a.objectsByID[objectID]
	base := uint64(obj.Base)
	end := base + uint64(obj.Size)
	return addr >= base && addr+n <= end
}

// firstObjectInvalid returns the lowest address of the write outside its bound
// object; when the start is already outside, the start itself is returned.
func (a *analysisState) firstObjectInvalid(objectID string, addr, n uint64) uint64 {
	obj := a.objectsByID[objectID]
	base := uint64(obj.Base)
	end := base + uint64(obj.Size)
	if addr < base || addr >= end {
		return addr
	}
	return end
}

// victimsOf lists declared objects other than the bound one that the committed
// write overlaps, in sorted ID order. Zero-length writes overlap nothing.
func (a *analysisState) victimsOf(boundID string, addr, n uint64) []string {
	victims := []string{}
	if n == 0 {
		return victims
	}
	writeEnd := addr + n
	for _, id := range a.sortedObjectIDs {
		if id == boundID {
			continue
		}
		obj := a.objectsByID[id]
		objBase := uint64(obj.Base)
		objEnd := objBase + uint64(obj.Size)
		if addr < objEnd && objBase < writeEnd {
			victims = append(victims, id)
		}
	}
	return victims
}

// firstInvalid returns the first interval address outside the linear-memory limit.
func firstInvalid(addr, n, limit uint64) uint64 {
	if addr >= limit {
		return addr
	}
	return limit
}

// storeWidth maps a store operation kind to its written byte width.
func storeWidth(kind operationKind) uint64 {
	switch kind {
	case operationKindStore8:
		return 1
	case operationKindStore16:
		return 2
	default:
		return 4
	}
}

// writeOpcode reconstructs the numeric opcode of the instruction at bodyOffset:
// prefixed 0xfc instructions are reported as 0xfc00|sub-opcode, others as their byte.
func writeOpcode(body []byte, bodyOffset uint32) uint32 {
	first := uint32(body[bodyOffset])
	if first != 0xfc {
		return first
	}
	return 0xfc00 | uint32(body[bodyOffset+1])
}

// tagForWrite returns the provenance a destination byte receives from a write:
// the value's own provenance plus the current write event id. A clean constant
// value therefore clears any prior input source and prior write ids.
func tagForWrite(value tag, eventID uint64) tag {
	return tag{
		sources: cloneStrings(value.sources),
		writes:  appendSortedUint64(cloneUint64(value.writes), eventID),
	}
}

// originFromTag converts an internal tag into the report origin shape.
func originFromTag(t tag) AnalysisOrigin {
	return AnalysisOrigin{
		Sources: cloneStrings(t.sources),
		Writes:  cloneUint64(t.writes),
	}
}

// unionTag returns the sorted union of two provenance tags.
func unionTag(a, b tag) tag {
	return tag{
		sources: mergeStrings(a.sources, b.sources),
		writes:  mergeUint64(a.writes, b.writes),
	}
}

func cloneStrings(in []string) []string {
	if len(in) == 0 {
		return []string{}
	}
	out := make([]string, len(in))
	copy(out, in)
	return out
}

func cloneUint64(in []uint64) []uint64 {
	if len(in) == 0 {
		return []uint64{}
	}
	out := make([]uint64, len(in))
	copy(out, in)
	return out
}

func mergeStrings(a, b []string) []string {
	out := make([]string, 0, len(a)+len(b))
	i, j := 0, 0
	for i < len(a) || j < len(b) {
		switch {
		case j >= len(b) || (i < len(a) && a[i] < b[j]):
			out = append(out, a[i])
			i++
		case i >= len(a) || b[j] < a[i]:
			out = append(out, b[j])
			j++
		default:
			out = append(out, a[i])
			i++
			j++
		}
	}
	return out
}

func mergeUint64(a, b []uint64) []uint64 {
	out := make([]uint64, 0, len(a)+len(b))
	i, j := 0, 0
	for i < len(a) || j < len(b) {
		switch {
		case j >= len(b) || (i < len(a) && a[i] < b[j]):
			out = append(out, a[i])
			i++
		case i >= len(a) || b[j] < a[i]:
			out = append(out, b[j])
			j++
		default:
			out = append(out, a[i])
			i++
			j++
		}
	}
	return out
}

func appendSortedUint64(sorted []uint64, v uint64) []uint64 {
	// Event ids are allocated in increasing execution order, so a write's own
	// event id is always larger than every dependency it carries.
	return append(sorted, v)
}
