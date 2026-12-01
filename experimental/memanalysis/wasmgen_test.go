package memanalysis

import (
	"github.com/tetratelabs/wazero/internal/wasm"
)

// This file builds small, finite Wasm modules directly in Go for the contract
// tests. The encoding is hand-written WebAssembly 1.0 binary format, restricted
// to the same i32-only, single-memory subset that Analyze accepts.

// u32 encodes an unsigned LEB128 value.
func u32(v uint32) []byte {
	var out []byte
	for {
		b := byte(v & 0x7f)
		v >>= 7
		if v == 0 {
			return append(out, b)
		}
		out = append(out, b|0x80)
	}
}

// s32 encodes a signed LEB128 value.
func s32(v int32) []byte {
	var out []byte
	more := true
	for more {
		b := byte(v & 0x7f)
		v >>= 7
		if (v == 0 && b&0x40 == 0) || (v == -1 && b&0x40 != 0) {
			more = false
		} else {
			b |= 0x80
		}
		out = append(out, b)
	}
	return out
}

// section wraps content in a Wasm section with the given id.
func section(id byte, content []byte) []byte {
	return append(append([]byte{id}, u32(uint32(len(content)))...), content...)
}

// name encodes a length-prefixed UTF-8 name.
func name(s string) []byte {
	return append(u32(uint32(len(s))), s...)
}

// funcBuilder assembles one function body and records each write instruction's
// Body offset together with its bound object.
type funcBuilder struct {
	body   []byte
	writes []targetRef
}

type targetRef struct {
	offset uint32
	object string
}

func (f *funcBuilder) emit(b ...byte) { f.body = append(f.body, b...) }

func (f *funcBuilder) emitBytes(b []byte) { f.body = append(f.body, b...) }

// write records a write instruction at the current Body offset.
func (f *funcBuilder) write(object string, b ...byte) {
	f.writes = append(f.writes, targetRef{offset: uint32(len(f.body)), object: object})
	f.emit(b...)
}

func (f *funcBuilder) end() { f.emit(wasm.OpcodeEnd) }

// i32Const emits i32.const.
func (f *funcBuilder) i32Const(v int32) {
	f.emit(wasm.OpcodeI32Const)
	f.emitBytes(s32(v))
}

// store8Opcode emits just i32.store8 with a zero memarg; the address and value
// must already be on the value stack in Wasm order.
func (f *funcBuilder) store8Opcode(object string) {
	f.write(object, wasm.OpcodeI32Store8, 0, 0)
}

// store8Value emits i32.store8 writing a constant value to a constant address.
// Wasm store operands are pushed address first, value last, so value ends on
// top of the stack and is popped first by the store.
func (f *funcBuilder) store8Value(object string, value, addr int32) {
	f.i32Const(addr)
	f.i32Const(value)
	f.write(object, wasm.OpcodeI32Store8, 0, 0)
}

// store8FromLoad emits i32.store8 at storeAddr whose value is a narrow load
// from loadAddr.
func (f *funcBuilder) store8FromLoad(object string, storeAddr, loadAddr int32) {
	f.i32Const(storeAddr)
	f.load8U(loadAddr)
	f.write(object, wasm.OpcodeI32Store8, 0, 0)
}

// store32Value emits i32.store writing a constant 32-bit value to an address.
func (f *funcBuilder) store32Value(object string, value, addr int32) {
	f.i32Const(addr)
	f.i32Const(value)
	f.write(object, wasm.OpcodeI32Store, 2, 0)
}

// store32FromLoad emits i32.store at storeAddr whose value is a 4-byte load
// from loadAddr.
func (f *funcBuilder) store32FromLoad(object string, storeAddr, loadAddr int32) {
	f.i32Const(storeAddr)
	f.load32(loadAddr)
	f.write(object, wasm.OpcodeI32Store, 2, 0)
}

// store16Wide emits i32.store16 where the static offset pushes the wide
// effective address past the 32-bit operand without truncating the sum.
func (f *funcBuilder) store16Wide(object string, value, addr int32, staticOffset uint32) {
	f.i32Const(addr)
	f.i32Const(value)
	f.write(object, wasm.OpcodeI32Store16, 1)
	f.emitBytes(u32(staticOffset))
}

// load32 emits i32.load at the given dynamic base with a zero static offset.
func (f *funcBuilder) load32(addr int32) {
	f.i32Const(addr)
	f.emit(wasm.OpcodeI32Load, 2, 0)
}

// load8U emits i32.load8_u.
func (f *funcBuilder) load8U(addr int32) {
	f.i32Const(addr)
	f.emit(wasm.OpcodeI32Load8U, 0, 0)
}

// memoryCopy emits memory.copy with all operands already on the stack.
func (f *funcBuilder) memoryCopy(object string) {
	f.write(object, wasm.OpcodeMiscPrefix)
	f.emitBytes(u32(uint32(wasm.OpcodeMiscMemoryCopy)))
	f.emit(0, 0)
}

// memoryFill emits memory.fill with all operands already on the stack.
func (f *funcBuilder) memoryFill(object string) {
	f.write(object, wasm.OpcodeMiscPrefix)
	f.emitBytes(u32(uint32(wasm.OpcodeMiscMemoryFill)))
	f.emit(0)
}

// moduleSpec is the declarative input to buildModule.
type moduleSpec struct {
	funcs   []*funcBuilder
	exports []string
	min     uint32
	max     uint32
	data    []dataSegment
}

type dataSegment struct {
	offset uint32
	bytes  []byte
}

// buildModule assembles a complete Wasm binary and a target list covering every
// write instruction recorded by the function builders.
func buildModule(spec moduleSpec) ([]byte, []Target) {
	b := []byte{0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00}

	// Type section: every function has type () -> ().
	typeContent := []byte{1, 0x60, 0, 0}
	b = append(b, section(wasm.SectionIDType, typeContent)...)

	// Function section: every function uses type 0.
	funcContent := []byte{byte(len(spec.funcs))}
	for range spec.funcs {
		funcContent = append(funcContent, 0)
	}
	b = append(b, section(wasm.SectionIDFunction, funcContent)...)

	// Memory section: one non-shared memory with explicit min and max.
	memContent := []byte{1, 0x01}
	memContent = append(memContent, u32(spec.min)...)
	memContent = append(memContent, u32(spec.max)...)
	b = append(b, section(wasm.SectionIDMemory, memContent)...)

	// Export section.
	exportContent := []byte{byte(len(spec.exports))}
	for i, exp := range spec.exports {
		exportContent = append(exportContent, name(exp)...)
		exportContent = append(exportContent, wasm.ExternTypeFunc, byte(i))
	}
	b = append(b, section(wasm.SectionIDExport, exportContent)...)

	// Code section.
	codeContent := []byte{byte(len(spec.funcs))}
	for _, fn := range spec.funcs {
		fn.end()
		entry := append([]byte{0x00}, fn.body...) // zero local declarations
		codeContent = append(codeContent, u32(uint32(len(entry)))...)
		codeContent = append(codeContent, entry...)
	}
	b = append(b, section(wasm.SectionIDCode, codeContent)...)

	// Active data segments, if any.
	if len(spec.data) > 0 {
		dataContent := []byte{byte(len(spec.data))}
		for _, seg := range spec.data {
			dataContent = append(dataContent, 0x00)
			dataContent = append(dataContent, wasm.OpcodeI32Const)
			dataContent = append(dataContent, s32(int32(seg.offset))...)
			dataContent = append(dataContent, wasm.OpcodeEnd)
			dataContent = append(dataContent, u32(uint32(len(seg.bytes)))...)
			dataContent = append(dataContent, seg.bytes...)
		}
		b = append(b, section(wasm.SectionIDData, dataContent)...)
	}

	var targets []Target
	for i, fn := range spec.funcs {
		for _, ref := range fn.writes {
			targets = append(targets, Target{
				Function: uint32(i),
				Offset:   ref.offset,
				Object:   ref.object,
			})
		}
	}
	return b, targets
}
