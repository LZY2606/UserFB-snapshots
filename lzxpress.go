package prefetch

// XPRESS Huffman decompressor (MS-FRS2 section 4.1.3).
//
// This implementation is a defensive rework of the reference algorithm:
//   - the prefix tree is built inline in fixed-size arrays instead of heap
//     allocated pointer nodes, which removes per-chunk pointer allocations;
//   - every input access is bounds checked, so truncated or corrupted input
//     produces an error instead of an out of range panic;
//   - every loop is bounded by the amount of expected output, so a corrupted
//     bit stream cannot make the parser spin;
//   - running out of input before a chunk is fully produced is an error
//     rather than a silently zero filled buffer.

import (
	"encoding/binary"
	"errors"
)

var (
	errXpressCorrupt = errors.New("lzxpress: corrupt compressed data")
	errXpressTree    = errors.New("lzxpress: invalid huffman code table")
)

const (
	xpressMaxChunkSize = 65536
	xpressTreeNodes    = 1024
	xpressSymbolCount  = 512

	// Producing one output byte consumes at least one input bit, so a valid
	// chunk never needs more bit operations than output bytes times the
	// widest possible code. The bound turns endless loops on damaged input
	// into a deterministic error.
	xpressMaxBitOps = xpressMaxChunkSize * 16
)

// huffmanTree stores the prefix tree inline: node 0 is the root, a child
// value of 0 means the branch does not exist and leaf nodes carry the
// decoded symbol.
type huffmanTree struct {
	child  [xpressTreeNodes][2]uint16
	leaf   [xpressTreeNodes]bool
	symbol [xpressTreeNodes]uint16
}

// build constructs the canonical prefix tree from the 512 four bit code
// lengths stored in the 256 byte chunk header. The resulting tree is
// identical to the reference construction (symbols ordered by code length
// and then by symbol value) but invalid tables are rejected.
func (t *huffmanTree) build(lengths *[xpressSymbolCount]uint8) error {
	var count [16]uint32
	for _, length := range lengths {
		count[length]++
	}
	if count[0] == xpressSymbolCount {
		return errXpressTree
	}

	// Canonical code bookkeeping: verify that no code length is
	// oversubscribed and remember the first code of every length group.
	var nextCode [16]uint32
	var code uint32
	for bits := 1; bits <= 15; bits++ {
		code <<= 1
		if code+count[bits] > 1<<uint(bits) {
			return errXpressTree
		}
		nextCode[bits] = code
		code += count[bits]
	}

	nextNode := uint16(1)
	for sym := 0; sym < xpressSymbolCount; sym++ {
		bits := lengths[sym]
		if bits == 0 {
			continue
		}
		mask := nextCode[bits]
		nextCode[bits]++

		node := uint16(0)
		for b := bits; b > 1; b-- {
			bit := uint16((mask >> (b - 1)) & 1)
			child := t.child[node][bit]
			if child == 0 {
				if int(nextNode) >= xpressTreeNodes {
					return errXpressTree
				}
				child = nextNode
				nextNode++
				t.child[node][bit] = child
			}
			if t.leaf[child] {
				return errXpressTree
			}
			node = child
		}

		bit := uint16(mask & 1)
		leaf := t.child[node][bit]
		if leaf != 0 || t.leaf[node] {
			return errXpressTree
		}
		if int(nextNode) >= xpressTreeNodes {
			return errXpressTree
		}
		leaf = nextNode
		nextNode++
		t.child[node][bit] = leaf
		t.leaf[leaf] = true
		t.symbol[leaf] = uint16(sym)
	}
	return nil
}

// bitReader is a 32 bit accumulator that mirrors the reference bit stream:
// bits are consumed from the most significant end and 16 more bits are
// refilled whenever fewer than 16 remain.
type bitReader struct {
	source []byte
	index  int
	mask   uint32
	bits   uint32
}

func newBitReader(input []byte, position int) (*bitReader, error) {
	if position < 0 || position+4 > len(input) {
		return nil, errXpressCorrupt
	}
	return &bitReader{
		source: input,
		index:  position + 4,
		mask: uint32(binary.LittleEndian.Uint16(input[position:]))<<16 |
			uint32(binary.LittleEndian.Uint16(input[position+2:])),
		bits: 32,
	}, nil
}

func (b *bitReader) lookup(n uint32) uint32 {
	if n == 0 {
		return 0
	}
	return b.mask >> (32 - n)
}

func (b *bitReader) skip(n uint32) error {
	b.mask <<= n
	b.bits -= n
	if b.bits < 16 {
		if b.index+2 > len(b.source) {
			return errXpressCorrupt
		}
		b.mask += uint32(binary.LittleEndian.Uint16(
			b.source[b.index:b.index+2])) << (16 - b.bits)
		b.index += 2
		b.bits += 16
	}
	return nil
}

// readByte consumes one raw byte (the extended match length encoding) and
// fails explicitly instead of indexing past the input.
func (b *bitReader) readByte() (byte, error) {
	if b.index >= len(b.source) {
		return 0, errXpressCorrupt
	}
	value := b.source[b.index]
	b.index++
	return value, nil
}

// readUint16 consumes two raw bytes with the same explicit bounds check.
func (b *bitReader) readUint16() (uint32, error) {
	if b.index+2 > len(b.source) {
		return 0, errXpressCorrupt
	}
	value := uint32(binary.LittleEndian.Uint16(
		b.source[b.index : b.index+2]))
	b.index += 2
	return value, nil
}

func (t *huffmanTree) decodeSymbol(bstr *bitReader) (uint32, error) {
	node := uint16(0)
	// A valid code is at most 15 bits long.
	for depth := 0; depth < 15; depth++ {
		bit := bstr.lookup(1)
		if err := bstr.skip(1); err != nil {
			return 0, err
		}
		node = t.child[node][bit]
		if node == 0 {
			return 0, errXpressCorrupt
		}
		if t.leaf[node] {
			return uint32(t.symbol[node]), nil
		}
	}
	return 0, errXpressCorrupt
}

// LZXpressHuffmanDecompressChunk decodes one chunk (at most 65536 output
// bytes) and returns the next input and output positions. The signature is
// kept for callers that drive the chunk decoder directly.
func LZXpressHuffmanDecompressChunk(
	inIdx int,
	input []byte,
	outIdx int,
	output []byte,
	chunkSize int,
) (int, int, error) {
	if inIdx < 0 || outIdx < 0 || chunkSize < 0 ||
		inIdx+256 > len(input) ||
		outIdx > len(output) || outIdx+chunkSize > len(output) {
		return inIdx, outIdx, errXpressCorrupt
	}

	var lengths [xpressSymbolCount]uint8
	for i := 0; i < 256; i++ {
		value := input[inIdx+i]
		lengths[2*i] = value & 0x0f
		lengths[2*i+1] = value >> 4
	}

	var tree huffmanTree
	if err := tree.build(&lengths); err != nil {
		return inIdx, outIdx, err
	}

	bstr, err := newBitReader(input, inIdx+256)
	if err != nil {
		return inIdx, outIdx, err
	}

	i := outIdx
	chunkEnd := outIdx + chunkSize
	for bitOps := 0; i < chunkEnd; bitOps++ {
		if bitOps > xpressMaxBitOps {
			return bstr.index, i, errXpressCorrupt
		}

		symbol, err := tree.decodeSymbol(bstr)
		if err != nil {
			return bstr.index, i, err
		}

		if symbol < 256 {
			output[i] = byte(symbol)
			i++
			continue
		}

		symbol -= 256
		length := symbol & 15
		symbol >>= 4

		offset := int32(0)
		if symbol != 0 {
			offset = int32(bstr.lookup(symbol))
		}
		offset |= 1 << symbol
		offset = -offset

		if length == 15 {
			extra, err := bstr.readByte()
			if err != nil {
				return bstr.index, i, err
			}
			length = uint32(extra) + 15

			if length == 270 {
				extra16, err := bstr.readUint16()
				if err != nil {
					return bstr.index, i, err
				}
				length = extra16
			}
		}

		if err := bstr.skip(symbol); err != nil {
			return bstr.index, i, err
		}

		length += 3
		if i+int(length) > len(output) || i+int(offset) < 0 {
			return bstr.index, i, errXpressCorrupt
		}

		for ; length > 0; length-- {
			srcIdx := i + int(offset)
			if srcIdx < 0 || srcIdx >= len(output) || i >= len(output) {
				return bstr.index, i, errXpressCorrupt
			}
			output[i] = output[srcIdx]
			i++
		}
	}

	if bstr.index <= inIdx {
		// A chunk must consume input; refuse to loop on damaged data.
		return bstr.index, i, errXpressCorrupt
	}
	return bstr.index, i, nil
}

// maxDecompressRatio bounds how much output a compressed input is allowed
// to expand to. Real prefetch data compresses by roughly 4 to 8 times; the
// generous margin below rejects corrupted size fields before the output
// buffer is allocated.
const maxDecompressRatio = 32

// minimumCompressedInput returns the smallest input that could possibly
// encode outputSize bytes: every 64 KiB chunk needs its own 256 byte code
// table plus a bit stream.
func minimumCompressedInput(outputSize int) int {
	chunks := (outputSize + xpressMaxChunkSize - 1) / xpressMaxChunkSize
	return chunks * (256 + 4)
}

// LZXpressHuffmanDecompress expands the XPRESS Huffman stream in input into
// exactly outputSize bytes. Truncated input, invalid code tables and output
// overruns all result in an error; the partial output buffer is still
// returned alongside the error as in the original API.
func LZXpressHuffmanDecompress(input []byte, outputSize int) ([]byte, error) {
	if outputSize <= 0 {
		return []byte{}, nil
	}
	if outputSize > maxUncompressedSize ||
		len(input) < minimumCompressedInput(outputSize) ||
		outputSize > maxDecompressRatio*len(input) {
		return []byte{}, errXpressCorrupt
	}

	output := make([]byte, outputSize)
	inIdx, outIdx := 0, 0
	for outIdx < outputSize {
		chunkSize := outputSize - outIdx
		if chunkSize > xpressMaxChunkSize {
			chunkSize = xpressMaxChunkSize
		}

		nextIn, nextOut, err := LZXpressHuffmanDecompressChunk(
			inIdx, input, outIdx, output, chunkSize)
		if err != nil {
			return output, err
		}
		inIdx, outIdx = nextIn, nextOut
	}
	return output, nil
}
