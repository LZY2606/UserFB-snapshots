package memanalysis

import (
	"fmt"
	"math"

	"github.com/tetratelabs/wazero/api"
	"github.com/tetratelabs/wazero/internal/engine/interpreter"
	"github.com/tetratelabs/wazero/internal/leb128"
	"github.com/tetratelabs/wazero/internal/wasm"
)

// validateModule enforces the memanalysis module restrictions and enumerates
// every write instruction in the module, including writes in uncalled
// functions and unreachable code. The returned map is keyed by local function
// index and Body offset; the empty value marks a recognized write opcode.
func validateModule(module *wasm.Module) (map[uint32]map[uint32]struct{}, uint64, error) {
	if len(module.ImportSection) != 0 || module.ImportFunctionCount != 0 ||
		module.ImportGlobalCount != 0 || module.ImportMemoryCount != 0 || module.ImportTableCount != 0 {
		return nil, 0, fmt.Errorf("memanalysis: imported definitions are not supported")
	}
	if module.StartSection != nil {
		return nil, 0, fmt.Errorf("memanalysis: start functions are not supported")
	}
	if len(module.TableSection) != 0 || len(module.ElementSection) != 0 {
		return nil, 0, fmt.Errorf("memanalysis: tables and element segments are not supported")
	}
	if module.MemorySection == nil {
		return nil, 0, fmt.Errorf("memanalysis: exactly one memory is required")
	}
	mem := module.MemorySection
	if mem.IsShared {
		return nil, 0, fmt.Errorf("memanalysis: shared memory is not supported")
	}
	if mem.Min < 1 {
		return nil, 0, fmt.Errorf("memanalysis: memory min must be at least one page")
	}
	if !mem.IsMaxEncoded || mem.Max == 0 {
		return nil, 0, fmt.Errorf("memanalysis: memory max must be explicitly declared")
	}
	if mem.Max > 2 {
		return nil, 0, fmt.Errorf("memanalysis: memory max must not exceed two pages")
	}
	for _, seg := range module.DataSection {
		if seg.Passive {
			return nil, 0, fmt.Errorf("memanalysis: only active data segments are supported")
		}
	}
	for i, g := range module.GlobalSection {
		if g.Type.ValType != wasm.ValueTypeI32 {
			return nil, 0, fmt.Errorf("memanalysis: global %d has unsupported value type 0x%x", i, g.Type.ValType)
		}
	}
	for i, typeIndex := range module.FunctionSection {
		ft := &module.TypeSection[typeIndex]
		for _, vt := range ft.Params {
			if vt != wasm.ValueTypeI32 {
				return nil, 0, fmt.Errorf("memanalysis: function %d has a non-i32 parameter", i)
			}
		}
		if len(ft.Results) > 1 {
			return nil, 0, fmt.Errorf("memanalysis: function %d has more than one result", i)
		}
		for _, vt := range ft.Results {
			if vt != wasm.ValueTypeI32 {
				return nil, 0, fmt.Errorf("memanalysis: function %d has a non-i32 result", i)
			}
		}
	}

	sites := make(map[uint32]map[uint32]struct{}, len(module.CodeSection))
	for funcIndex := range module.CodeSection {
		code := &module.CodeSection[funcIndex]
		for _, vt := range code.LocalTypes {
			if vt != wasm.ValueTypeI32 {
				return nil, 0, fmt.Errorf("memanalysis: function %d has a non-i32 local", funcIndex)
			}
		}
		funcSites, err := walkBody(uint32(funcIndex), code.Body)
		if err != nil {
			return nil, 0, err
		}
		sites[uint32(funcIndex)] = funcSites
	}
	initialMemoryBytes := uint64(mem.Min) * uint64(wasm.MemoryPageSize)
	return sites, initialMemoryBytes, nil
}

// allowedSingleByteOpcodes is the set of non-prefixed opcodes the analysis
// supports. Every other byte, including in unreachable code, is rejected.
var allowedSingleByteOpcodes = map[byte]struct{}{
	wasm.OpcodeUnreachable: {}, wasm.OpcodeNop: {},
	wasm.OpcodeBlock: {}, wasm.OpcodeLoop: {}, wasm.OpcodeIf: {},
	wasm.OpcodeElse: {}, wasm.OpcodeEnd: {},
	wasm.OpcodeBr: {}, wasm.OpcodeBrIf: {}, wasm.OpcodeBrTable: {},
	wasm.OpcodeReturn: {}, wasm.OpcodeCall: {},
	wasm.OpcodeDrop: {}, wasm.OpcodeSelect: {},
	wasm.OpcodeLocalGet: {}, wasm.OpcodeLocalSet: {}, wasm.OpcodeLocalTee: {},
	wasm.OpcodeGlobalGet: {}, wasm.OpcodeGlobalSet: {},
	wasm.OpcodeI32Load:   {},
	wasm.OpcodeI32Load8S: {}, wasm.OpcodeI32Load8U: {},
	wasm.OpcodeI32Load16S: {}, wasm.OpcodeI32Load16U: {},
	wasm.OpcodeI32Store: {}, wasm.OpcodeI32Store8: {}, wasm.OpcodeI32Store16: {},
	wasm.OpcodeMemorySize: {}, wasm.OpcodeMemoryGrow: {},
	wasm.OpcodeI32Const: {},
	wasm.OpcodeI32Eqz:   {}, wasm.OpcodeI32Eq: {}, wasm.OpcodeI32Ne: {},
	wasm.OpcodeI32LtS: {}, wasm.OpcodeI32LtU: {},
	wasm.OpcodeI32GtS: {}, wasm.OpcodeI32GtU: {},
	wasm.OpcodeI32LeS: {}, wasm.OpcodeI32LeU: {},
	wasm.OpcodeI32GeS: {}, wasm.OpcodeI32GeU: {},
	wasm.OpcodeI32Clz: {}, wasm.OpcodeI32Ctz: {}, wasm.OpcodeI32Popcnt: {},
	wasm.OpcodeI32Add: {}, wasm.OpcodeI32Sub: {}, wasm.OpcodeI32Mul: {},
	wasm.OpcodeI32DivS: {}, wasm.OpcodeI32DivU: {},
	wasm.OpcodeI32RemS: {}, wasm.OpcodeI32RemU: {},
	wasm.OpcodeI32And: {}, wasm.OpcodeI32Or: {}, wasm.OpcodeI32Xor: {},
	wasm.OpcodeI32Shl: {}, wasm.OpcodeI32ShrS: {}, wasm.OpcodeI32ShrU: {},
	wasm.OpcodeI32Rotl: {}, wasm.OpcodeI32Rotr: {},
}

// walkBody scans one function Body, rejecting unsupported encodings and
// recording the offset of every write opcode.
func walkBody(funcIndex uint32, body []byte) (map[uint32]struct{}, error) {
	sites := map[uint32]struct{}{}
	pc := 0
	for pc < len(body) {
		offset := pc
		op := body[pc]
		pc++
		switch {
		case op == wasm.OpcodeMiscPrefix:
			sub, n, err := leb128.LoadUint32(body[pc:])
			if err != nil {
				return nil, fmt.Errorf("memanalysis: function %d: malformed misc opcode at offset %d", funcIndex, offset)
			}
			pc += int(n)
			switch wasm.OpcodeMisc(sub) {
			case wasm.OpcodeMiscMemoryCopy:
				// Two reserved zero memory indexes.
				if pc+2 > len(body) || body[pc] != 0 || body[pc+1] != 0 {
					return nil, fmt.Errorf("memanalysis: function %d: malformed memory.copy at offset %d", funcIndex, offset)
				}
				pc += 2
				sites[uint32(offset)] = struct{}{}
			case wasm.OpcodeMiscMemoryFill:
				// One reserved zero memory index.
				if pc+1 > len(body) || body[pc] != 0 {
					return nil, fmt.Errorf("memanalysis: function %d: malformed memory.fill at offset %d", funcIndex, offset)
				}
				pc++
				sites[uint32(offset)] = struct{}{}
			default:
				return nil, fmt.Errorf("memanalysis: function %d: unsupported misc opcode 0x%x at offset %d", funcIndex, sub, offset)
			}
		case op == wasm.OpcodeVecPrefix, op == wasm.OpcodeAtomicPrefix:
			return nil, fmt.Errorf("memanalysis: function %d: prefixed opcode 0x%x at offset %d is not supported", funcIndex, op, offset)
		default:
			if _, ok := allowedSingleByteOpcodes[op]; !ok {
				return nil, fmt.Errorf("memanalysis: function %d: unsupported opcode 0x%x at offset %d", funcIndex, op, offset)
			}
			if err := skipImmediates(funcIndex, body, op, &pc); err != nil {
				return nil, err
			}
			switch op {
			case wasm.OpcodeI32Store:
				sites[uint32(offset)] = struct{}{}
			case wasm.OpcodeI32Store8:
				sites[uint32(offset)] = struct{}{}
			case wasm.OpcodeI32Store16:
				sites[uint32(offset)] = struct{}{}
			}
		}
	}
	return sites, nil
}

// skipImmediates advances pc past any immediates of op. Block type indices are
// rejected because the supported subset only has empty or i32 block types.
func skipImmediates(funcIndex uint32, body []byte, op byte, pc *int) error {
	readU32 := func(what string) (uint32, error) {
		v, n, err := leb128.LoadUint32(body[*pc:])
		if err != nil {
			return 0, fmt.Errorf("memanalysis: function %d: malformed %s: %w", funcIndex, what, err)
		}
		*pc += int(n)
		return v, nil
	}
	switch op {
	case wasm.OpcodeBlock, wasm.OpcodeLoop, wasm.OpcodeIf:
		if *pc >= len(body) {
			return fmt.Errorf("memanalysis: function %d: truncated block type", funcIndex)
		}
		bt := body[*pc]
		*pc++
		if bt != 0x40 && bt != wasm.ValueTypeI32 {
			return fmt.Errorf("memanalysis: function %d: block type 0x%x is not supported", funcIndex, bt)
		}
	case wasm.OpcodeBr, wasm.OpcodeBrIf, wasm.OpcodeCall,
		wasm.OpcodeLocalGet, wasm.OpcodeLocalSet, wasm.OpcodeLocalTee,
		wasm.OpcodeGlobalGet, wasm.OpcodeGlobalSet:
		if _, err := readU32("immediate"); err != nil {
			return err
		}
	case wasm.OpcodeBrTable:
		count, err := readU32("br_table target count")
		if err != nil {
			return err
		}
		for i := uint32(0); i <= count; i++ { // targets plus default
			if _, err = readU32("br_table target"); err != nil {
				return err
			}
		}
	case wasm.OpcodeI32Const:
		if _, n, err := leb128.LoadInt32(body[*pc:]); err != nil {
			return fmt.Errorf("memanalysis: function %d: malformed i32.const: %w", funcIndex, err)
		} else {
			*pc += int(n)
		}
	case wasm.OpcodeI32Load, wasm.OpcodeI32Load8S, wasm.OpcodeI32Load8U,
		wasm.OpcodeI32Load16S, wasm.OpcodeI32Load16U,
		wasm.OpcodeI32Store, wasm.OpcodeI32Store8, wasm.OpcodeI32Store16:
		if _, err := readU32("memarg alignment"); err != nil {
			return err
		}
		if _, err := readU32("memarg offset"); err != nil {
			return err
		}
	case wasm.OpcodeMemorySize, wasm.OpcodeMemoryGrow:
		if *pc >= len(body) || body[*pc] != 0 {
			return fmt.Errorf("memanalysis: function %d: malformed memory immediate", funcIndex)
		}
		*pc++
	}
	return nil
}

// validatePlan checks every manifest constraint before the first function is
// executed and converts the plan into its interpreter-level representation.
func validatePlan(plan Plan, module *wasm.Module, writeSites map[uint32]map[uint32]struct{},
	initialMemoryBytes uint64) (*interpreter.AnalysisPlan, error) {
	if len(plan.Objects) == 0 {
		return nil, fmt.Errorf("memanalysis: at least one object is required")
	}
	objectIDs := map[string]struct{}{}
	type interval struct {
		lo, hi uint64
	}
	objectIntervals := make([]interval, 0, len(plan.Objects))
	internalObjects := make([]interpreter.AnalysisObject, 0, len(plan.Objects))
	for _, o := range plan.Objects {
		if o.ID == "" {
			return nil, fmt.Errorf("memanalysis: object ids must be non-empty")
		}
		if _, dup := objectIDs[o.ID]; dup {
			return nil, fmt.Errorf("memanalysis: duplicate object id %q", o.ID)
		}
		objectIDs[o.ID] = struct{}{}
		if o.Size == 0 {
			return nil, fmt.Errorf("memanalysis: object %q must be non-empty", o.ID)
		}
		lo := uint64(o.Base)
		hi, overflow := addOverflow(lo, uint64(o.Size))
		if overflow || hi > initialMemoryBytes {
			return nil, fmt.Errorf("memanalysis: object %q lies outside the initial memory", o.ID)
		}
		for _, existing := range objectIntervals {
			if lo < existing.hi && existing.lo < hi {
				return nil, fmt.Errorf("memanalysis: object %q overlaps another declared object", o.ID)
			}
		}
		objectIntervals = append(objectIntervals, interval{lo, hi})
		internalObjects = append(internalObjects, interpreter.AnalysisObject{ID: o.ID, Base: o.Base, Size: o.Size})
	}

	sourceIDs := map[string]struct{}{}
	sourceIntervals := []interval{}
	internalSources := make([]interpreter.AnalysisSource, 0, len(plan.Sources))
	for _, s := range plan.Sources {
		if s.ID == "" {
			return nil, fmt.Errorf("memanalysis: source ids must be non-empty")
		}
		if _, dup := sourceIDs[s.ID]; dup {
			return nil, fmt.Errorf("memanalysis: duplicate source id %q", s.ID)
		}
		sourceIDs[s.ID] = struct{}{}
		if len(s.Bytes) == 0 {
			return nil, fmt.Errorf("memanalysis: source %q must be non-empty", s.ID)
		}
		lo := uint64(s.Offset)
		hi, overflow := addOverflow(lo, uint64(len(s.Bytes)))
		if overflow || hi > initialMemoryBytes {
			return nil, fmt.Errorf("memanalysis: source %q lies outside linear memory", s.ID)
		}
		for _, existing := range sourceIntervals {
			if lo < existing.hi && existing.lo < hi {
				return nil, fmt.Errorf("memanalysis: source %q overlaps another declared source", s.ID)
			}
		}
		sourceIntervals = append(sourceIntervals, interval{lo, hi})
		internalSources = append(internalSources, interpreter.AnalysisSource{
			ID: s.ID, Offset: s.Offset, Bytes: append([]byte(nil), s.Bytes...),
		})
	}

	// Targets must cover every write instruction exactly once, and only writes.
	seen := map[[2]uint32]struct{}{}
	internalTargets := make([]interpreter.AnalysisTarget, 0, len(plan.Targets))
	expectedCount := 0
	for _, funcSites := range writeSites {
		expectedCount += len(funcSites)
	}
	if len(plan.Targets) != expectedCount {
		return nil, fmt.Errorf("memanalysis: targets must cover all %d write instructions, got %d", expectedCount, len(plan.Targets))
	}
	for _, t := range plan.Targets {
		if _, ok := objectIDs[t.Object]; !ok {
			return nil, fmt.Errorf("memanalysis: target references unknown object %q", t.Object)
		}
		funcSites, ok := writeSites[t.Function]
		if !ok || int(t.Function) >= len(module.CodeSection) {
			return nil, fmt.Errorf("memanalysis: target references unknown function %d", t.Function)
		}
		if _, ok := funcSites[t.Offset]; !ok {
			return nil, fmt.Errorf("memanalysis: target function %d offset %d is not a write instruction", t.Function, t.Offset)
		}
		key := [2]uint32{t.Function, t.Offset}
		if _, dup := seen[key]; dup {
			return nil, fmt.Errorf("memanalysis: duplicate target for function %d offset %d", t.Function, t.Offset)
		}
		seen[key] = struct{}{}
		internalTargets = append(internalTargets, interpreter.AnalysisTarget{
			Function: t.Function, Offset: t.Offset, Object: t.Object,
		})
	}

	internalCalls := make([]interpreter.AnalysisCall, 0, len(plan.Calls))
	for i, c := range plan.Calls {
		exp, ok := module.Exports[c.Export]
		if !ok || exp.Type != api.ExternTypeFunc {
			return nil, fmt.Errorf("memanalysis: call %d references missing function export %q", i+1, c.Export)
		}
		ft := module.TypeSection[module.FunctionSection[exp.Index]]
		if len(c.Args) != ft.ParamNumInUint64 {
			return nil, fmt.Errorf("memanalysis: call %d to %q expects %d args, got %d",
				i+1, c.Export, ft.ParamNumInUint64, len(c.Args))
		}
		args := make([]uint64, len(c.Args))
		for j, a := range c.Args {
			args[j] = uint64(a)
		}
		internalCalls = append(internalCalls, interpreter.AnalysisCall{Export: c.Export, Args: args})
	}

	return &interpreter.AnalysisPlan{
		Objects: internalObjects,
		Sources: internalSources,
		Targets: internalTargets,
		Calls:   internalCalls,
	}, nil
}

// addOverflow returns the sum and whether it overflowed the uint64 range.
func addOverflow(a, b uint64) (uint64, bool) {
	if a > math.MaxUint64-b {
		return 0, true
	}
	return a + b, false
}
