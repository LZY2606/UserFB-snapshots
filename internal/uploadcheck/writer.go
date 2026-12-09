// A tiny MaxMind DB writer used to synthesize a large database.
package main

import (
	"encoding/binary"
	"math"
)

const (
	KPointer = 1
	KString  = 2
	KDouble  = 3
	KBytes   = 4
	KUint16  = 5
	KUint32  = 6
	KMap     = 7
	KInt32   = 8
	KUint64  = 9
	KArray   = 11
	KBool    = 14
)

type Enc struct{ B []byte }

func (e *Enc) Off() uint32 { return uint32(len(e.B)) }

func (e *Enc) Ctrl(kind, size int) {
	var hdr byte
	ext := kind > 7
	if !ext {
		hdr = byte(kind << 5)
	}
	var extra []byte
	switch {
	case size < 29:
		hdr |= byte(size)
	case size < 285:
		hdr |= 29
		extra = []byte{byte(size - 29)}
	case size < 65821:
		hdr |= 30
		v := size - 285
		extra = []byte{byte(v >> 8), byte(v)}
	default:
		hdr |= 31
		v := size - 65821
		extra = []byte{byte(v >> 16), byte(v >> 8), byte(v)}
	}
	e.B = append(e.B, hdr)
	if ext {
		e.B = append(e.B, byte(kind-7))
	}
	e.B = append(e.B, extra...)
}

func (e *Enc) Ptr(p uint32) {
	switch {
	case p < 2048:
		e.B = append(e.B, 0x20|byte(p>>8)&7, byte(p))
	case p < 2048+524288:
		v := p - 2048
		e.B = append(e.B, 0x28|byte(v>>16)&7, byte(v>>8), byte(v))
	case p < 526336+134217728:
		v := p - 526336
		e.B = append(e.B, 0x30|byte(v>>24)&7, byte(v>>16), byte(v>>8), byte(v))
	default:
		e.B = append(e.B, 0x38, byte(p>>24), byte(p>>16), byte(p>>8), byte(p))
	}
}

func (e *Enc) Str(s string) { e.Ctrl(KString, len(s)); e.B = append(e.B, s...) }
func (e *Enc) Map(n int)    { e.Ctrl(KMap, n) }
func (e *Enc) Arr(n int)    { e.Ctrl(KArray, n) }
func (e *Enc) Bool(b bool) {
	if b {
		e.Ctrl(KBool, 1)
	} else {
		e.Ctrl(KBool, 0)
	}
}
func (e *Enc) Double(f float64) {
	e.Ctrl(KDouble, 8)
	e.B = binary.BigEndian.AppendUint64(e.B, math.Float64bits(f))
}
func (e *Enc) uintN(kind int, v uint64) {
	n := 0
	for x := v; x > 0; x >>= 8 {
		n++
	}
	e.Ctrl(kind, n)
	for i := n - 1; i >= 0; i-- {
		e.B = append(e.B, byte(v>>(8*i)))
	}
}
func (e *Enc) U16(v uint16) { e.uintN(KUint16, uint64(v)) }
func (e *Enc) U32(v uint32) { e.uintN(KUint32, uint64(v)) }
func (e *Enc) U64(v uint64) { e.uintN(KUint64, v) }

// Tree writes a complete binary tree with depth levels. Leaf j points to
// data record leafData[j] (an offset in the data section) or is empty if
// leafData[j] < 0.
func Tree(depth int, recordSize int, leafData []int64) ([]byte, uint32) {
	nodeCount := uint32(1)<<depth - 1
	mult := recordSize / 4
	out := make([]byte, int(nodeCount)*mult)
	val := func(child uint32) uint32 {
		if child < nodeCount {
			return child
		}
		j := child - nodeCount
		if leafData[j] < 0 {
			return nodeCount
		}
		return nodeCount + 16 + uint32(leafData[j])
	}
	for i := uint32(0); i < nodeCount; i++ {
		l, r := val(2*i+1), val(2*i+2)
		o := int(i) * mult
		switch recordSize {
		case 24:
			out[o], out[o+1], out[o+2] = byte(l>>16), byte(l>>8), byte(l)
			out[o+3], out[o+4], out[o+5] = byte(r>>16), byte(r>>8), byte(r)
		case 28:
			out[o], out[o+1], out[o+2] = byte(l>>16), byte(l>>8), byte(l)
			out[o+3] = byte((l>>24)&0xF)<<4 | byte((r>>24)&0xF)
			out[o+4], out[o+5], out[o+6] = byte(r>>16), byte(r>>8), byte(r)
		case 32:
			binary.BigEndian.PutUint32(out[o:], l)
			binary.BigEndian.PutUint32(out[o+4:], r)
		}
	}
	return out, nodeCount
}

var Marker = []byte("\xAB\xCD\xEFMaxMind.com")

type Meta struct {
	IPVersion  int
	RecordSize int
	NodeCount  uint32
	DBType     string
	// Tail, if set, replaces the encoded metadata (used for corrupt variants).
}

func (m Meta) Encode() []byte {
	var e Enc
	e.Map(9)
	e.Str("binary_format_major_version")
	e.U16(2)
	e.Str("binary_format_minor_version")
	e.U16(0)
	e.Str("build_epoch")
	e.U64(1765000000)
	e.Str("database_type")
	e.Str(m.DBType)
	e.Str("description")
	e.Map(1)
	e.Str("en")
	e.Str("synthetic upload fixture")
	e.Str("ip_version")
	e.U16(uint16(m.IPVersion))
	e.Str("languages")
	e.Arr(1)
	e.Str("en")
	e.Str("node_count")
	e.U32(m.NodeCount)
	e.Str("record_size")
	e.U16(uint16(m.RecordSize))
	return e.B
}

// Assemble glues tree, separator, data and metadata.
func Assemble(tree, data, meta []byte) []byte {
	out := make([]byte, 0, len(tree)+16+len(data)+len(Marker)+len(meta))
	out = append(out, tree...)
	out = append(out, make([]byte, 16)...)
	out = append(out, data...)
	out = append(out, Marker...)
	out = append(out, meta...)
	return out
}
