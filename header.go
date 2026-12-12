package rpm

import (
	"bytes"
	"encoding/binary"
	"io"
	"io/ioutil"
	"sort"
)

const (
	r_MaxHeaderSize = 33554432

	// r_MaxHeaderIndexCount bounds the number of entries in a header index.
	// Real packages describe even very large file lists with a handful of
	// array-valued tags, so an index with far more entries than this is a
	// strong indication of a malformed or hostile header. The bound also keeps
	// the memory used to reject such a header small.
	r_MaxHeaderIndexCount = 65536
)

var r_HeaderMagic = []byte{0x8E, 0xAD, 0xE8}

// A Header stores metadata about an rpm package.
type Header struct {
	Version int
	Tags    map[int]*Tag
	Size    int
}

// GetTag returns the tag with the given identifier.
//
// Nil is returned if the specified tag does not exist or the header is nil.
func (c *Header) GetTag(id int) *Tag {
	if c == nil || len(c.Tags) == 0 {
		return nil
	}
	return c.Tags[id]
}

type rpmHeader [16]byte

func (b rpmHeader) Magic() []byte   { return b[:3] }
func (b rpmHeader) Version() int    { return int(b[3]) }
func (b rpmHeader) IndexCount() int { return int(binary.BigEndian.Uint32(b[8:12])) }
func (b rpmHeader) Size() int       { return int(binary.BigEndian.Uint32(b[12:16])) }

type rpmIndex [16]byte

func (b rpmIndex) Tag() int        { return int(binary.BigEndian.Uint32(b[:4])) }
func (b rpmIndex) Type() TagType   { return TagType(binary.BigEndian.Uint32(b[4:8])) }
func (b rpmIndex) Offset() int     { return int(binary.BigEndian.Uint32(b[8:12])) }
func (b rpmIndex) ValueCount() int { return int(binary.BigEndian.Uint32(b[12:16])) }

// fixedValueSize returns the on-disk size of a single value of a fixed-width
// type. The second return value is false for variable-width types.
func fixedValueSize(t TagType) (int64, bool) {
	switch t {
	case TagTypeNull:
		return 0, true
	case TagTypeChar, TagTypeInt8, TagTypeBinary:
		return 1, true
	case TagTypeInt16:
		return 2, true
	case TagTypeInt32:
		return 4, true
	case TagTypeInt64:
		return 8, true
	}
	return 0, false
}

// indexValueSize returns the minimum number of bytes an index entry occupies in
// the store. For string types this is one terminating NUL byte per string.
func indexValueSize(t TagType, count int64) (int64, bool) {
	switch t {
	case TagTypeString, TagTypeStringArray, TagTypeI18NString:
		return count, true
	}
	size, ok := fixedValueSize(t)
	if !ok {
		return 0, false
	}
	return size * count, true
}

func valueOutOfRangeError(t TagType, index int) error {
	switch t {
	case TagTypeBinary:
		return errorf("binary value for index %d is out of range", index)
	case TagTypeChar:
		return errorf("uint8 value for index %d is out of range", index)
	case TagTypeInt8:
		return errorf("int8 value for index %d is out of range", index)
	case TagTypeInt16:
		return errorf("int16 value for index %d is out of range", index)
	case TagTypeInt32:
		return errorf("int32 value for index %d is out of range", index)
	case TagTypeInt64:
		return errorf("int64 value for index %d is out of range", index)
	case TagTypeString, TagTypeStringArray, TagTypeI18NString:
		return errorf("[]string value for index %d is out of range", index)
	}
	return errorf("value for index %d is out of range", index)
}

// indexValue is an index entry together with the resolved byte range of its
// value in the store.
type indexValue struct {
	index int   // 1-based index, used in error messages
	start int64 // start offset in the store
	end   int64 // end offset in the store (exclusive)
}

// readHeader reads an RPM package file header structure from r.
func readHeader(r io.Reader, pad bool) (*Header, error) {
	// decode the header structure header
	var hdrBytes rpmHeader
	if _, err := io.ReadFull(r, hdrBytes[:]); err != nil {
		return nil, err
	}
	if !bytes.Equal(hdrBytes.Magic(), r_HeaderMagic) {
		return nil, errorf("invalid header magic: %0X", hdrBytes.Magic())
	}
	if hdrBytes.Version() != 1 {
		return nil, errorf("unsupported header version: %d", hdrBytes.Version())
	}
	storeSize := int64(hdrBytes.Size())
	indexCount := int64(hdrBytes.IndexCount())
	if storeSize > r_MaxHeaderSize {
		return nil, errorf(
			"header size exceeds the maximum of %d: %d",
			r_MaxHeaderSize,
			storeSize,
		)
	}
	if indexCount > r_MaxHeaderIndexCount {
		return nil, errorf(
			"header index count exceeds the maximum of %d: %d",
			r_MaxHeaderIndexCount,
			indexCount,
		)
	}
	if indexCount*16 > r_MaxHeaderSize {
		return nil, errorf(
			"header index size exceeds the maximum of %d: %d",
			r_MaxHeaderSize,
			indexCount*16,
		)
	}

	// Read the whole index with io.ReadFull. A plain Read may legitimately
	// return a short buffer, which would misalign every following index entry
	// when the input is a stream.
	indexBuf := make([]byte, indexCount*16)
	if _, err := io.ReadFull(r, indexBuf); err != nil {
		return nil, err
	}

	// Validate every index entry before reading the store or allocating any
	// tag value. This rejects entries whose declared value range cannot fit in
	// the store (for example a huge value count) as well as a set of entries
	// whose minimum sizes together exceed the store. Since one byte per string
	// is a lower bound, this bounds both the total size of the values and the
	// work needed to scan them by the size of the store.
	var declared int64
	for i := int64(0); i < indexCount; i++ {
		ix := rpmIndex(indexBuf[i*16 : (i+1)*16])
		off := int64(ix.Offset())
		count := int64(ix.ValueCount())
		if off >= storeSize {
			return nil, errorf(
				"offset of index %d is out of range: %d",
				i,
				off,
			)
		}
		if count < 1 {
			return nil, errorf("invalid value count for index %d: %d", i, count)
		}
		need, ok := indexValueSize(ix.Type(), count)
		if !ok {
			return nil, errorf("unknown index data type: %0X", ix.Type())
		}
		if need > storeSize-off {
			return nil, valueOutOfRangeError(ix.Type(), int(i+1))
		}
		declared += need
		if declared > storeSize {
			return nil, errorf("values for index %d exceed the store size", i+1)
		}
	}

	// decode the store
	buf := make([]byte, storeSize)
	if _, err := io.ReadFull(r, buf); err != nil {
		return nil, err
	}

	// Resolve the exact byte range of every value before allocating any tag
	// value. Strings are scanned to their terminating NUL, which rejects
	// unterminated strings.
	//
	// Entries are resolved in offset order and their ranges must be disjoint:
	// range aliasing is rejected as soon as it is found. This keeps every byte
	// of the store scanned at most once and prevents a header from pointing
	// many tags at the same bytes, which would otherwise let a small header be
	// expanded into a much larger set of values.
	values := make([]indexValue, 0, indexCount)
	for i := int64(0); i < indexCount; i++ {
		ix := rpmIndex(indexBuf[i*16 : (i+1)*16])
		if ix.Type() == TagTypeNull {
			continue
		}
		values = append(values, indexValue{
			index: int(i + 1),
			start: int64(ix.Offset()),
		})
	}
	sort.Slice(values, func(i, j int) bool { return values[i].start < values[j].start })

	var maxEnd int64
	for v := range values {
		iv := &values[v]
		ix := rpmIndex(indexBuf[(iv.index-1)*16 : iv.index*16])
		if iv.start < maxEnd {
			return nil, errorf("values for index %d overlap", iv.index)
		}
		start := iv.start
		end := start
		switch ix.Type() {
		case TagTypeString, TagTypeStringArray, TagTypeI18NString:
			for s := int64(0); s < int64(ix.ValueCount()); s++ {
				if end >= storeSize {
					return nil, valueOutOfRangeError(ix.Type(), iv.index)
				}
				j := bytes.IndexByte(buf[end:], 0)
				if j < 0 {
					return nil, valueOutOfRangeError(ix.Type(), iv.index)
				}
				end += int64(j) + 1
			}
		default:
			size, _ := fixedValueSize(ix.Type())
			end = start + size*int64(ix.ValueCount())
		}
		iv.end = end
		maxEnd = end
	}

	// Decode the values. Every string is known to be NUL terminated and in
	// range, and every fixed-width value fits in the store, from the checks
	// above.
	tags := make(map[int]*Tag, indexCount)
	for i := int64(0); i < indexCount; i++ {
		ix := rpmIndex(indexBuf[i*16 : (i+1)*16])
		o := int(ix.Offset())
		n := int(ix.ValueCount())
		var v interface{}
		switch ix.Type() {
		case TagTypeBinary, TagTypeChar, TagTypeInt8:
			a := make([]byte, n)
			copy(a, buf[o:o+n])
			v = a

		case TagTypeInt16:
			a := make([]int64, n)
			for j := 0; j < n; j++ {
				a[j] = int64(binary.BigEndian.Uint16(buf[o : o+2]))
				o += 2
			}
			v = a

		case TagTypeInt32:
			a := make([]int64, n)
			for j := 0; j < n; j++ {
				a[j] = int64(binary.BigEndian.Uint32(buf[o : o+4]))
				o += 4
			}
			v = a

		case TagTypeInt64:
			a := make([]int64, n)
			for j := 0; j < n; j++ {
				a[j] = int64(binary.BigEndian.Uint64(buf[o : o+8]))
				o += 8
			}
			v = a

		case TagTypeString, TagTypeStringArray, TagTypeI18NString:
			a := make([]string, n)
			for s := 0; s < n; s++ {
				j := bytes.IndexByte(buf[o:], 0)
				a[s] = string(buf[o : o+j])
				o += j + 1
			}
			v = a

		case TagTypeNull:
			// nothing to do here
		}
		tags[ix.Tag()] = &Tag{
			ID:    ix.Tag(),
			Type:  ix.Type(),
			Value: v,
		}
	}

	// pad to next header
	var padding int64
	if pad {
		if padding = int64(8-(hdrBytes.Size()%8)) % 8; padding != 0 {
			if _, err := io.CopyN(ioutil.Discard, r, padding); err != nil {
				return nil, err
			}
		}
	}

	return &Header{
		Version: hdrBytes.Version(),
		Tags:    tags,
		Size:    16 + hdrBytes.Size() + hdrBytes.IndexCount()*16 + int(padding),
	}, nil
}
