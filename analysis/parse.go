package analysis

import (
	"bytes"
	"fmt"
	"io"

	"github.com/tetratelabs/wabin/leb128"
	"github.com/tetratelabs/wabin/wasm"
)

// instr is one parsed instruction in a Code.Body byte slice.
type instr struct {
	// off is the byte offset of the opcode within Code.Body.
	off int
	op  byte

	// Generic unsigned LEB immediates.
	u  uint32 // local index / label depth / call index / reserved memory index
	u2 uint32 // second index (memarg alignment or second table/memory index)

	// memarg for load/store instructions: alignment hint and static offset.
	memAlign  uint32
	memOffset uint32

	// i32.const signed value.
	i32v int32
	// i64.const signed value (only used to stay in sync while scanning).
	i64v int64

	// blocktype raw signed-33 value: -64 means empty (0x40), -1 means i32
	// (0x7f), a non-negative value is a TypeSection index.
	bt int64

	// Memory access classification (zero for non-memory instructions).
	width int // 1, 2, 4, 8, 16 ...
	read  bool
	write bool

	// br_table targets.
	targets []uint32
	def     uint32

	// Structural resolution (indices into parsedFunc.ins).
	endAt  int // matching OpcodeEnd for block/loop/if
	elseAt int // OpcodeElse index for if (-1 when absent)

	// modeled is true when the analyzer has dedicated semantics for the op.
	modeled bool
	// unsupportedReason is set for decoded-but-not-modeled instructions.
	unsupportedReason string
}

// parsedFunc is the fully scanned and structurally checked body of one defined
// function.
type parsedFunc struct {
	fidx wasm.Index
	body []byte
	ins  []*instr
	nLoc int // number of local slots (parameters + Code.LocalTypes)
}

// parseBody decodes a function body using the shared leb128 readers and the
// wasm opcode constants. It never guesses instruction boundaries byte by
// byte: every immediate shape is decoded through leb128 or fixed-width reads.
//
// Truncated immediates, LEB overflow and structurally unmatched control
// instructions produce an error; callers convert that into a nil report.
func parseBody(fidx wasm.Index, body []byte, nLocals int, typeIdx wasm.Index, types []*wasm.FunctionType) (*parsedFunc, error) {
	pf := &parsedFunc{fidx: fidx, body: body, nLoc: nLocals}
	r := bytes.NewReader(body)

	for r.Len() > 0 {
		start := len(body) - r.Len()
		op, err := r.ReadByte()
		if err != nil {
			return nil, fmt.Errorf("function %d body offset %d: read opcode: %w", fidx, start, err)
		}
		in := &instr{off: start, op: op, elseAt: -1}
		if err := decodeImmediates(r, in); err != nil {
			return nil, fmt.Errorf("function %d body offset %d opcode 0x%02x: %w", fidx, start, op, err)
		}
		pf.ins = append(pf.ins, in)
	}

	if len(pf.ins) == 0 || pf.ins[len(pf.ins)-1].op != wasm.OpcodeEnd {
		return nil, fmt.Errorf("function %d: body does not end with OpcodeEnd", fidx)
	}

	if err := pf.resolveStructure(); err != nil {
		return nil, err
	}
	if err := pf.checkIndices(fidx, nLocals, typeIdx, types); err != nil {
		return nil, err
	}
	pf.markModeled()
	return pf, nil
}

// readU32 reads an unsigned LEB128 immediate with the shared decoder.
func readU32(r *bytes.Reader, what string) (uint32, error) {
	v, _, err := leb128.DecodeUint32(r)
	if err != nil {
		return 0, fmt.Errorf("decode %s: %w", what, err)
	}
	return v, nil
}

func readI32(r *bytes.Reader, what string) (int32, error) {
	v, _, err := leb128.DecodeInt32(r)
	if err != nil {
		return 0, fmt.Errorf("decode %s: %w", what, err)
	}
	return v, nil
}

func readI64(r *bytes.Reader, what string) (int64, error) {
	v, _, err := leb128.DecodeInt64(r)
	if err != nil {
		return 0, fmt.Errorf("decode %s: %w", what, err)
	}
	return v, nil
}

// decodeImmediates consumes exactly the immediate bytes of one opcode so the
// scanner stays in sync with the real instruction stream.
func decodeImmediates(r *bytes.Reader, in *instr) error {
	op := in.op
	switch op {
	case wasm.OpcodeUnreachable, wasm.OpcodeNop,
		wasm.OpcodeElse, wasm.OpcodeEnd,
		wasm.OpcodeReturn, wasm.OpcodeDrop, wasm.OpcodeSelect:
		// no immediates

	case wasm.OpcodeBlock, wasm.OpcodeLoop, wasm.OpcodeIf:
		bt, _, err := leb128.DecodeInt33AsInt64(r)
		if err != nil {
			return fmt.Errorf("block type: %w", err)
		}
		in.bt = bt

	case wasm.OpcodeBr, wasm.OpcodeBrIf:
		v, err := readU32(r, "label index")
		if err != nil {
			return err
		}
		in.u = v

	case wasm.OpcodeBrTable:
		n, err := readU32(r, "br_table target count")
		if err != nil {
			return err
		}
		in.targets = make([]uint32, n)
		for i := uint32(0); i < n; i++ {
			v, err := readU32(r, "br_table target")
			if err != nil {
				return err
			}
			in.targets[i] = v
		}
		d, err := readU32(r, "br_table default")
		if err != nil {
			return err
		}
		in.def = d

	case wasm.OpcodeCall:
		v, err := readU32(r, "call function index")
		if err != nil {
			return err
		}
		in.u = v

	case wasm.OpcodeCallIndirect:
		t, err := readU32(r, "call_indirect type index")
		if err != nil {
			return err
		}
		tb, err := readU32(r, "call_indirect table index")
		if err != nil {
			return err
		}
		in.u = t
		in.u2 = tb

	case wasm.OpcodeTypedSelect:
		n, err := readU32(r, "typed select type count")
		if err != nil {
			return err
		}
		for i := uint32(0); i < n; i++ {
			b, err := r.ReadByte()
			if err != nil {
				return fmt.Errorf("read typed select value type: %w", err)
			}
			_ = b // type is validated by the module; scanning only needs the byte
		}

	case wasm.OpcodeLocalGet, wasm.OpcodeLocalSet, wasm.OpcodeLocalTee:
		v, err := readU32(r, "local index")
		if err != nil {
			return err
		}
		in.u = v

	case wasm.OpcodeGlobalGet, wasm.OpcodeGlobalSet:
		v, err := readU32(r, "global index")
		if err != nil {
			return err
		}
		in.u = v

	case wasm.OpcodeTableGet, wasm.OpcodeTableSet:
		v, err := readU32(r, "table index")
		if err != nil {
			return err
		}
		in.u = v

	case wasm.OpcodeI32Load, wasm.OpcodeI64Load, wasm.OpcodeF32Load, wasm.OpcodeF64Load,
		wasm.OpcodeI32Load8S, wasm.OpcodeI32Load8U, wasm.OpcodeI32Load16S, wasm.OpcodeI32Load16U,
		wasm.OpcodeI64Load8S, wasm.OpcodeI64Load8U, wasm.OpcodeI64Load16S, wasm.OpcodeI64Load16U,
		wasm.OpcodeI64Load32S, wasm.OpcodeI64Load32U,
		wasm.OpcodeI32Store, wasm.OpcodeI64Store, wasm.OpcodeF32Store, wasm.OpcodeF64Store,
		wasm.OpcodeI32Store8, wasm.OpcodeI32Store16, wasm.OpcodeI64Store8, wasm.OpcodeI64Store16,
		wasm.OpcodeI64Store32:
		align, err := readU32(r, "memarg alignment")
		if err != nil {
			return err
		}
		off, err := readU32(r, "memarg offset")
		if err != nil {
			return err
		}
		in.memAlign = align
		in.memOffset = off
		classifyMemoryOp(in, op)

	case wasm.OpcodeMemorySize, wasm.OpcodeMemoryGrow:
		v, err := readU32(r, "memory index reserved byte")
		if err != nil {
			return err
		}
		in.u = v

	case wasm.OpcodeI32Const:
		v, err := readI32(r, "i32.const value")
		if err != nil {
			return err
		}
		in.i32v = v

	case wasm.OpcodeI64Const:
		v, err := readI64(r, "i64.const value")
		if err != nil {
			return err
		}
		in.i64v = v

	case wasm.OpcodeF32Const:
		if _, err := ioReadFull(r, 4); err != nil {
			return fmt.Errorf("f32.const immediate: %w", err)
		}
	case wasm.OpcodeF64Const:
		if _, err := ioReadFull(r, 8); err != nil {
			return fmt.Errorf("f64.const immediate: %w", err)
		}

	// All plain numeric/comparison/conversion/sign-extension opcodes have no
	// immediates.
	case wasm.OpcodeI32Eqz, wasm.OpcodeI32Eq, wasm.OpcodeI32Ne,
		wasm.OpcodeI32LtS, wasm.OpcodeI32LtU, wasm.OpcodeI32GtS, wasm.OpcodeI32GtU,
		wasm.OpcodeI32LeS, wasm.OpcodeI32LeU,
		wasm.OpcodeI64Eqz, wasm.OpcodeI64Eq, wasm.OpcodeI64Ne,
		wasm.OpcodeI64LtS, wasm.OpcodeI64LtU, wasm.OpcodeI64GtS, wasm.OpcodeI64GtU,
		wasm.OpcodeI64LeS, wasm.OpcodeI64LeU,
		wasm.OpcodeF32Eq, wasm.OpcodeF32Ne, wasm.OpcodeF32Lt, wasm.OpcodeF32Gt, wasm.OpcodeF32Le, wasm.OpcodeF32Ge,
		wasm.OpcodeF64Eq, wasm.OpcodeF64Ne, wasm.OpcodeF64Lt, wasm.OpcodeF64Gt, wasm.OpcodeF64Le, wasm.OpcodeF64Ge,
		wasm.OpcodeI32Clz, wasm.OpcodeI32Ctz, wasm.OpcodeI32Popcnt,
		wasm.OpcodeI32Add, wasm.OpcodeI32Sub, wasm.OpcodeI32Mul,
		wasm.OpcodeI32DivS, wasm.OpcodeI32DivU, wasm.OpcodeI32RemS, wasm.OpcodeI32RemU,
		wasm.OpcodeI32And, wasm.OpcodeI32Or, wasm.OpcodeI32Xor,
		wasm.OpcodeI32Shl, wasm.OpcodeI32ShrS, wasm.OpcodeI32ShrU, wasm.OpcodeI32Rotl, wasm.OpcodeI32Rotr,
		wasm.OpcodeI64Clz, wasm.OpcodeI64Ctz, wasm.OpcodeI64Popcnt,
		wasm.OpcodeI64Add, wasm.OpcodeI64Sub, wasm.OpcodeI64Mul,
		wasm.OpcodeI64DivS, wasm.OpcodeI64DivU, wasm.OpcodeI64RemS, wasm.OpcodeI64RemU,
		wasm.OpcodeI64And, wasm.OpcodeI64Or, wasm.OpcodeI64Xor,
		wasm.OpcodeI64Shl, wasm.OpcodeI64ShrS, wasm.OpcodeI64ShrU, wasm.OpcodeI64Rotl, wasm.OpcodeI64Rotr,
		wasm.OpcodeF32Abs, wasm.OpcodeF32Neg, wasm.OpcodeF32Ceil, wasm.OpcodeF32Floor,
		wasm.OpcodeF32Trunc, wasm.OpcodeF32Nearest, wasm.OpcodeF32Sqrt,
		wasm.OpcodeF32Add, wasm.OpcodeF32Sub, wasm.OpcodeF32Mul, wasm.OpcodeF32Div,
		wasm.OpcodeF32Min, wasm.OpcodeF32Max, wasm.OpcodeF32Copysign,
		wasm.OpcodeF64Abs, wasm.OpcodeF64Neg, wasm.OpcodeF64Ceil, wasm.OpcodeF64Floor,
		wasm.OpcodeF64Trunc, wasm.OpcodeF64Nearest, wasm.OpcodeF64Sqrt,
		wasm.OpcodeF64Add, wasm.OpcodeF64Sub, wasm.OpcodeF64Mul, wasm.OpcodeF64Div,
		wasm.OpcodeF64Min, wasm.OpcodeF64Max, wasm.OpcodeF64Copysign,
		wasm.OpcodeI32WrapI64,
		wasm.OpcodeI32TruncF32S, wasm.OpcodeI32TruncF32U, wasm.OpcodeI32TruncF64S, wasm.OpcodeI32TruncF64U,
		wasm.OpcodeI64ExtendI32S, wasm.OpcodeI64ExtendI32U,
		wasm.OpcodeI64TruncF32S, wasm.OpcodeI64TruncF32U, wasm.OpcodeI64TruncF64S, wasm.OpcodeI64TruncF64U,
		wasm.OpcodeF32ConvertI32S, wasm.OpcodeF32ConvertI32U, wasm.OpcodeF32ConvertI64S, wasm.OpcodeF32ConvertI64U,
		wasm.OpcodeF32DemoteF64,
		wasm.OpcodeF64ConvertI32S, wasm.OpcodeF64ConvertI32U, wasm.OpcodeF64ConvertI64S, wasm.OpcodeF64ConvertI64U,
		wasm.OpcodeF64PromoteF32,
		wasm.OpcodeI32ReinterpretF32, wasm.OpcodeI64ReinterpretF64,
		wasm.OpcodeF32ReinterpretI32, wasm.OpcodeF64ReinterpretI64,
		wasm.OpcodeI32Extend8S, wasm.OpcodeI32Extend16S,
		wasm.OpcodeI64Extend8S, wasm.OpcodeI64Extend16S, wasm.OpcodeI64Extend32S:
		// no immediates

	case wasm.OpcodeRefNull:
		if _, err := r.ReadByte(); err != nil {
			return fmt.Errorf("ref.null type: %w", err)
		}
	case wasm.OpcodeRefIsNull:
		// no immediates
	case wasm.OpcodeRefFunc:
		v, err := readU32(r, "ref.func index")
		if err != nil {
			return err
		}
		in.u = v

	case wasm.OpcodeMiscPrefix:
		return decodeMiscImmediates(r, in)
	case wasm.OpcodeVecPrefix:
		return decodeVecImmediates(r, in)

	default:
		// Unknown opcode in a module that passed standard validation cannot
		// happen for the supported feature set; treat as a scan error rather
		// than guessing the boundary.
		return fmt.Errorf("unknown opcode 0x%02x at offset %d", op, in.off)
	}
	return nil
}

func ioReadFull(r *bytes.Reader, n int) ([]byte, error) {
	buf := make([]byte, n)
	_, err := io.ReadFull(r, buf)
	return buf, err
}

// classifyMemoryOp fills width/read/write for the memory opcodes.
func classifyMemoryOp(in *instr, op byte) {
	switch op {
	case wasm.OpcodeI32Load:
		in.width, in.read = 4, true
	case wasm.OpcodeI32Load8S, wasm.OpcodeI32Load8U:
		in.width, in.read = 1, true
	case wasm.OpcodeI32Load16S, wasm.OpcodeI32Load16U:
		in.width, in.read = 2, true
	case wasm.OpcodeI32Store:
		in.width, in.write = 4, true
	case wasm.OpcodeI32Store8:
		in.width, in.write = 1, true
	case wasm.OpcodeI32Store16:
		in.width, in.write = 2, true
	// Non-i32 memory ops are still real accesses; record their width so the
	// bounds envelope stays conservative, but the engine flags them as
	// outside the modeled i32 subset.
	case wasm.OpcodeI64Load, wasm.OpcodeF64Load, wasm.OpcodeI64Store, wasm.OpcodeF64Store:
		in.width, in.read = 8, true
		if op == wasm.OpcodeI64Store || op == wasm.OpcodeF64Store {
			in.read, in.write = false, true
		}
	case wasm.OpcodeF32Load:
		in.width, in.read = 4, true
	case wasm.OpcodeF32Store:
		in.width, in.write = 4, true
	case wasm.OpcodeI64Load8S, wasm.OpcodeI64Load8U, wasm.OpcodeI64Store8:
		in.width = 1
		if op == wasm.OpcodeI64Store8 {
			in.write = true
		} else {
			in.read = true
		}
	case wasm.OpcodeI64Load16S, wasm.OpcodeI64Load16U, wasm.OpcodeI64Store16:
		in.width = 2
		if op == wasm.OpcodeI64Store16 {
			in.write = true
		} else {
			in.read = true
		}
	case wasm.OpcodeI64Load32S, wasm.OpcodeI64Load32U, wasm.OpcodeI64Store32:
		in.width = 4
		if op == wasm.OpcodeI64Store32 {
			in.write = true
		} else {
			in.read = true
		}
	}
}

func decodeMiscImmediates(r *bytes.Reader, in *instr) error {
	sub, err := readU32(r, "misc sub-opcode")
	if err != nil {
		return err
	}
	in.u2 = sub // stash sub-opcode in u2 for the engine
	switch sub {
	case 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07: // trunc_sat: no immediates
	case 0x08: // memory.init: data index, memory index
		if _, err := readU32(r, "memory.init data index"); err != nil {
			return err
		}
		if _, err := readU32(r, "memory.init memory index"); err != nil {
			return err
		}
	case 0x09: // data.drop
		if _, err := readU32(r, "data.drop index"); err != nil {
			return err
		}
	case 0x0a: // memory.copy: dst/src memory indices
		if _, err := readU32(r, "memory.copy dst"); err != nil {
			return err
		}
		if _, err := readU32(r, "memory.copy src"); err != nil {
			return err
		}
	case 0x0b: // memory.fill
		if _, err := readU32(r, "memory.fill index"); err != nil {
			return err
		}
	case 0x0c: // table.init
		if _, err := readU32(r, "table.init elem index"); err != nil {
			return err
		}
		if _, err := readU32(r, "table.init table index"); err != nil {
			return err
		}
	case 0x0d: // elem.drop
		if _, err := readU32(r, "elem.drop index"); err != nil {
			return err
		}
	case 0x0e: // table.copy
		if _, err := readU32(r, "table.copy dst"); err != nil {
			return err
		}
		if _, err := readU32(r, "table.copy src"); err != nil {
			return err
		}
	case 0x0f, 0x10, 0x11: // table.grow/size/fill
		if _, err := readU32(r, "table index"); err != nil {
			return err
		}
	default:
		return fmt.Errorf("unsupported misc sub-opcode 0x%02x at offset %d", sub, in.off)
	}
	return nil
}

func decodeVecImmediates(r *bytes.Reader, in *instr) error {
	sub, err := readU32(r, "vector sub-opcode")
	if err != nil {
		return err
	}
	in.u2 = sub
	switch {
	case sub == 0x0c: // v128.const: 16 bytes
		if _, err := ioReadFull(r, 16); err != nil {
			return fmt.Errorf("v128.const immediate: %w", err)
		}
	case sub == 0x0d: // v128.shuffle: 16 lane bytes
		if _, err := ioReadFull(r, 16); err != nil {
			return fmt.Errorf("v128.shuffle immediate: %w", err)
		}
	case (sub >= 0x00 && sub <= 0x0a) || sub == 0x0b || (sub >= 0x54 && sub <= 0x5b):
		// SIMD memory instructions carry a memarg; lane variants add one byte.
		align, err := readU32(r, "vec memarg alignment")
		if err != nil {
			return err
		}
		off, err := readU32(r, "vec memarg offset")
		if err != nil {
			return err
		}
		in.memAlign, in.memOffset = align, off
		in.width = 16
		if sub >= 0x54 && sub <= 0x5b {
			if _, err := r.ReadByte(); err != nil {
				return fmt.Errorf("vec lane immediate: %w", err)
			}
		}
		switch sub {
		case 0x0b, 0x58, 0x59, 0x5a, 0x5b:
			in.write = true
		default:
			in.read = true
		}
	case sub >= 0x15 && sub <= 0x1a: // lane extract/replace: one lane byte
		if _, err := r.ReadByte(); err != nil {
			return fmt.Errorf("vec lane index: %w", err)
		}
	default:
		// Most SIMD arithmetic instructions have no immediates.
	}
	return nil
}

// frame is a lexical control frame used while matching block/loop/if/end.
type parseFrame struct {
	header int
	kind   byte
	elseAt int
}

// resolveStructure matches control opcodes and validates branch depths against
// the lexical nesting.
func (pf *parsedFunc) resolveStructure() error {
	var stack []parseFrame
	for i, in := range pf.ins {
		switch in.op {
		case wasm.OpcodeBlock, wasm.OpcodeLoop, wasm.OpcodeIf:
			stack = append(stack, parseFrame{header: i, kind: in.op, elseAt: -1})
		case wasm.OpcodeElse:
			if len(stack) == 0 || stack[len(stack)-1].kind != wasm.OpcodeIf {
				return fmt.Errorf("function %d offset %d: OpcodeElse without matching OpcodeIf", pf.fidx, in.off)
			}
			stack[len(stack)-1].elseAt = i
			pf.ins[stack[len(stack)-1].header].elseAt = i
		case wasm.OpcodeEnd:
			if len(stack) == 0 {
				// The function body's final End closes the implicit function
				// expression; it is the last instruction and is expected here.
				if i != len(pf.ins)-1 {
					return fmt.Errorf("function %d offset %d: unexpected OpcodeEnd", pf.fidx, in.off)
				}
				continue
			}
			f := stack[len(stack)-1]
			stack = stack[:len(stack)-1]
			h := pf.ins[f.header]
			h.endAt = i
			h.elseAt = f.elseAt
			if h.op == wasm.OpcodeIf && f.elseAt == -1 {
				h.elseAt = -1
			}
		case wasm.OpcodeBr, wasm.OpcodeBrIf:
			depth := int(in.u)
			if depth < 0 || depth >= len(stack) {
				return fmt.Errorf("function %d offset %d: branch depth %d out of range (enclosing labels=%d)", pf.fidx, in.off, depth, len(stack))
			}
		case wasm.OpcodeBrTable:
			for _, t := range in.targets {
				if int(t) >= len(stack) {
					return fmt.Errorf("function %d offset %d: br_table target %d out of range", pf.fidx, in.off, t)
				}
			}
			if int(in.def) >= len(stack) {
				return fmt.Errorf("function %d offset %d: br_table default %d out of range", pf.fidx, in.off, in.def)
			}
		}
	}
	if len(stack) != 0 {
		f := stack[len(stack)-1]
		return fmt.Errorf("function %d offset %d: unclosed control instruction opcode 0x%02x", pf.fidx, pf.ins[f.header].off, pf.ins[f.header].op)
	}
	return nil
}

// checkIndices validates index immediates that are statically resolvable.
func (pf *parsedFunc) checkIndices(fidx wasm.Index, nLocals int, typeIdx wasm.Index, types []*wasm.FunctionType) error {
	for _, in := range pf.ins {
		switch in.op {
		case wasm.OpcodeLocalGet, wasm.OpcodeLocalSet, wasm.OpcodeLocalTee:
			if int(in.u) >= nLocals {
				return fmt.Errorf("function %d offset %d: local index %d out of range (locals=%d)", fidx, in.off, in.u, nLocals)
			}
		case wasm.OpcodeCall:
			// Function index space is checked by the engine against the module;
			// the parser only rejects absurd LEB values already bounded u32.
			_ = typeIdx
			_ = types
		case wasm.OpcodeBlock, wasm.OpcodeLoop, wasm.OpcodeIf:
			if in.bt >= 0 {
				if int(in.bt) >= len(types) {
					return fmt.Errorf("function %d offset %d: block type index %d out of range", fidx, in.off, in.bt)
				}
			}
		}
	}
	return nil
}

// markModeled sets modeled=true for the instruction subset the engine
// interprets exactly.
func (pf *parsedFunc) markModeled() {
	for _, in := range pf.ins {
		switch in.op {
		case wasm.OpcodeNop,
			wasm.OpcodeBlock, wasm.OpcodeLoop, wasm.OpcodeIf,
			wasm.OpcodeElse, wasm.OpcodeEnd,
			wasm.OpcodeBr, wasm.OpcodeBrIf, wasm.OpcodeReturn, wasm.OpcodeCall,
			wasm.OpcodeDrop, wasm.OpcodeSelect,
			wasm.OpcodeLocalGet, wasm.OpcodeLocalSet, wasm.OpcodeLocalTee,
			wasm.OpcodeI32Const,
			wasm.OpcodeI32Eqz, wasm.OpcodeI32Eq, wasm.OpcodeI32Ne,
			wasm.OpcodeI32LtS, wasm.OpcodeI32LtU, wasm.OpcodeI32GtS, wasm.OpcodeI32GtU,
			wasm.OpcodeI32LeS, wasm.OpcodeI32LeU,
			wasm.OpcodeI32Add, wasm.OpcodeI32Sub, wasm.OpcodeI32And,
			wasm.OpcodeI32Load, wasm.OpcodeI32Load8S, wasm.OpcodeI32Load8U,
			wasm.OpcodeI32Load16S, wasm.OpcodeI32Load16U,
			wasm.OpcodeI32Store, wasm.OpcodeI32Store8, wasm.OpcodeI32Store16:
			in.modeled = true
		case wasm.OpcodeUnreachable:
			in.unsupportedReason = "unreachable instruction is outside the modeled control subset"
		case wasm.OpcodeBrTable:
			in.unsupportedReason = "br_table is not supported"
		case wasm.OpcodeCallIndirect:
			in.unsupportedReason = "call_indirect is not supported (no table/indirect calls)"
		case wasm.OpcodeGlobalGet, wasm.OpcodeGlobalSet:
			in.unsupportedReason = "global variables are not supported"
		case wasm.OpcodeMemoryGrow:
			in.unsupportedReason = "memory.grow is not supported (memory size is fixed to the declared minimum)"
		case wasm.OpcodeMemorySize:
			in.unsupportedReason = "memory.size is not supported"
		case wasm.OpcodeRefNull, wasm.OpcodeRefIsNull, wasm.OpcodeRefFunc,
			wasm.OpcodeTableGet, wasm.OpcodeTableSet:
			in.unsupportedReason = "reference/table instructions are not supported"
		case wasm.OpcodeMiscPrefix:
			in.unsupportedReason = fmt.Sprintf("misc prefix opcode 0xfc sub-%d (bulk memory/table) is not supported", in.u2)
		case wasm.OpcodeVecPrefix:
			in.unsupportedReason = "SIMD/vector instructions are not supported"
		default:
			if in.width != 0 {
				in.unsupportedReason = fmt.Sprintf("non-i32 memory instruction opcode 0x%02x is outside the modeled i32 load/store subset", in.op)
			} else {
				in.unsupportedReason = fmt.Sprintf("instruction opcode 0x%02x is outside the supported subset", in.op)
			}
		}
	}
}
