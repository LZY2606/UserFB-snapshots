//go:generate go run ./internal/generate

// Package mkvparse provides push-style parser functions for parsing Matroska
// (`.mkv`, `.mka`, `.webm`) files.
package mkvparse

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"math"
	"os"
	"time"
)

////////////////////////////////////////////////////////////////////////////////
// Types
////////////////////////////////////////////////////////////////////////////////

// ElementID represents the EBML ID of an element.
// The supported EBML IDs are documented in the Matroska specification:
// https://www.matroska.org/technical/specs/index.html
type ElementID int64

type elementType int

const (
	unknownElementType elementType = 0
	uintegerType       elementType = 1
	integerType        elementType = 2
	binaryType         elementType = 3
	stringType         elementType = 4
	utf8Type           elementType = 5
	floatType          elementType = 6
	dateType           elementType = 7
	masterType         elementType = 8
)

// ElementInfo contains information about an element encountered in
// the stream, and is passed to the handler by the parser on parse events.
type ElementInfo struct {
	ElementOffset int64
	Offset        int64 // Data offset
	Size          int64
	Level         int
}

// Handler declares an interface for handling parse events
type Handler interface {
	// Return `true` to descend into the element, `false` to skip this element's children.
	HandleMasterBegin(ElementID, ElementInfo) (bool, error)
	HandleMasterEnd(ElementID, ElementInfo) error
	HandleString(ElementID, string, ElementInfo) error
	HandleInteger(ElementID, int64, ElementInfo) error
	HandleFloat(ElementID, float64, ElementInfo) error
	HandleDate(ElementID, time.Time, ElementInfo) error
	HandleBinary(ElementID, []byte, ElementInfo) error
}

////////////////////////////////////////////////////////////////////////////////

// Parse the file pointed to by `path`
func ParsePath(path string, handler Handler) error {
	file, err := os.Open(path)
	if err != nil {
		return err
	}
	defer file.Close()
	return Parse(file, handler)
}

// Parse the contents of `reader`
func Parse(reader io.Reader, handler Handler) error {
	// Buffering makes the many small header reads cheap and gives the parser
	// uniform behaviour across files, memory readers and streaming readers.
	br := newFastReader(reader)
	defer br.release()
	_, err := parseElements(br, 0, -1, 0, handler)
	if err != nil {
		// Reaching EOF while looking for the first byte of a new top-level
		// element means the stream ended on an element boundary.
		if errors.Is(err, errBoundaryEOF) {
			return nil
		}
		return err
	}
	return nil
}

// parseElements parses sibling elements starting at dataOffset. When size is
// non-negative the siblings are confined to `size` bytes of parent data
// (the parent's declared end is dataOffset+size); a negative size means
// "parse until EOF".
func parseElements(reader io.Reader, dataOffset int64, size int64, level int, handler Handler) (count int64, err error) {
	var parentEnd int64 = -1
	if size >= 0 {
		parentEnd = dataOffset + size
	}
	for size < 0 || count < size {
		elementCount, _, _, err := parseElementBounded(reader, dataOffset+count, level, -1, parentEnd, handler)
		if err != nil {
			if size >= 0 && errors.Is(err, errBoundaryEOF) {
				return count, truncatedError("reached end of stream before parent element ending at offset %d", parentEnd)
			}
			return -1, err
		}
		count = count + elementCount
	}
	return count, nil
}

// parseUnknownSizeElements parses the children of an unknown-size master
// element until the schema heuristic identifies a sibling/parent element ID
// (returned as nextID) or the stream ends at a boundary (errBoundaryEOF).
func parseUnknownSizeElements(reader io.Reader, dataOffset int64, unknownSizeParent ElementID, level int, handler Handler) (count int64, nextID ElementID, nextIDCount int64, err error) {
	for {
		elementCount, nextID, nextIDCount, err := parseElementBounded(reader, dataOffset+count, level, unknownSizeParent, -1, handler)
		if err != nil {
			return count, -1, -1, err
		}
		count = count + elementCount
		if nextID != -1 {
			return count, nextID, nextIDCount, nil
		}
	}
}

// skipUnknownSizeElements skips the children of an unknown-size master
// element without invoking callbacks, using the same termination heuristic.
func skipUnknownSizeElements(reader io.Reader, unknownSizeParent ElementID) (count int64, nextID ElementID, nextIDCount int64, err error) {
	for {
		id, idCount, err := readElementID(reader)
		if err != nil {
			if errors.Is(err, io.EOF) {
				return count, -1, -1, errBoundaryEOF
			}
			return -1, -1, -1, err
		}
		if isFinishUnknownSizeBlock(id, unknownSizeParent) {
			return count, id, idCount, nil
		}
		size, sizeCount, all1, err := readVarInt(reader)
		if err != nil {
			return -1, -1, -1, err
		}
		if all1 {
			return -1, -1, -1, malformedError("nested unknown-size element while skipping unknown-size parent %s", NameForElementID(unknownSizeParent))
		}
		if err := skipBytes(reader, size); err != nil {
			return -1, -1, -1, err
		}
		count = count + idCount + sizeCount + size
	}
}

func isFinishUnknownSizeBlock(id, parentID ElementID) bool {
	// TODO: Known size + End of file
	return isDescendantElement(parentID, id) || !isDescendantElement(id, parentID) || isRootElement(id)
}

// Parse one complete element.
// Recursively descends master elements.
// If unknownSizeParent is set, returns nextID and nextIDCount if it was read
// as the terminating element of an unknown-size block.
func parseElement(reader io.Reader, elementOffset int64, level int, unknownSizeParent ElementID, handler Handler) (count int64, nextID ElementID, nextIDCount int64, err error) {
	return parseElementBounded(reader, elementOffset, level, unknownSizeParent, -1, handler)
}

// parseElementBounded is parseElement with an optional parentEnd bound: the
// absolute offset at which the enclosing known-size parent's data ends.
func parseElementBounded(reader io.Reader, elementOffset int64, level int, unknownSizeParent ElementID, parentEnd int64, handler Handler) (count int64, nextID ElementID, nextIDCount int64, err error) {
	id, idCount, err := readElementID(reader)
	if err != nil {
		if errors.Is(err, io.EOF) {
			return -1, -1, -1, errBoundaryEOF
		}
		return -1, -1, -1, err
	}
	if unknownSizeParent != -1 && isFinishUnknownSizeBlock(id, unknownSizeParent) {
		return 0, id, idCount, nil
	}
	afterCount, err := parseElementAfterID(reader, id, elementOffset, elementOffset+idCount, level, unknownSizeParent, parentEnd, handler)
	if err != nil {
		return -1, -1, -1, err
	}
	return afterCount + idCount, -1, -1, nil
}

func parseElementAfterID(reader io.Reader, id ElementID, elementOffset int64, sizeOffset int64, level int, unknownSizeParent ElementID, parentEnd int64, handler Handler) (count int64, err error) {
	size, sizeCount, allOne, err := readVarInt(reader)
	if err != nil {
		return -1, err
	}
	typ := getElementType(id)
	dataOffset := sizeOffset + sizeCount
	info := ElementInfo{
		ElementOffset: elementOffset,
		Offset:        dataOffset,
		Size:          size,
		Level:         level,
	}

	if typ == masterType {
		if allOne {
			info.Size = -1
			descend, err := handler.HandleMasterBegin(id, info)
			if err != nil {
				return -1, err
			}

			var ucount int64
			var nextID ElementID
			var nextIDCount int64
			if descend {
				ucount, nextID, nextIDCount, err = parseUnknownSizeElements(reader, dataOffset, id, level+1, handler)
			} else {
				ucount, nextID, nextIDCount, err = skipUnknownSizeElements(reader, id)
			}
			if err != nil {
				if errors.Is(err, errBoundaryEOF) {
					// The stream ended at an element boundary inside this
					// unknown-length master: close it normally.
					if endErr := handler.HandleMasterEnd(id, info); endErr != nil {
						return -1, endErr
					}
					return sizeCount + ucount, nil
				}
				return -1, err
			}

			if err := handler.HandleMasterEnd(id, info); err != nil {
				return -1, err
			}

			afterCount := sizeCount + ucount
			if nextID == -1 {
				return afterCount, nil
			}
			// The terminating sibling ID was already read; parse it inline at
			// the same level and context as this unknown-size element.
			siblingOffset := dataOffset + ucount
			nextCount, err := parseElementAfterID(reader, nextID, siblingOffset, siblingOffset+nextIDCount, level, unknownSizeParent, parentEnd, handler)
			if err != nil {
				return -1, err
			}
			return afterCount + nextIDCount + nextCount, nil
		}

		if err := checkParentBound(dataOffset, size, parentEnd, id, elementOffset); err != nil {
			return -1, err
		}
		descend, err := handler.HandleMasterBegin(id, info)
		if err != nil {
			return -1, err
		}
		if descend {
			if _, err := parseElements(reader, dataOffset, size, level+1, handler); err != nil {
				return -1, err
			}
		} else {
			if err := skipBytes(reader, size); err != nil {
				return -1, err
			}
		}
		if err := handler.HandleMasterEnd(id, info); err != nil {
			return -1, err
		}
		return sizeCount + size, nil
	}

	// Only master elements may use the all-ones (unknown) size encoding.
	if allOne {
		return -1, malformedError("non-master element %s (ID %x) uses unknown length", NameForElementID(id), id)
	}
	if err := checkParentBound(dataOffset, size, parentEnd, id, elementOffset); err != nil {
		return -1, err
	}

	switch typ {
	case uintegerType:
		data, err := readFixedSize(reader, size, 8)
		if err != nil {
			return -1, err
		}
		err = handler.HandleInteger(id, int64(binary.BigEndian.Uint64(pad(data, 8))), info)
		if err != nil {
			return -1, err
		}
	case integerType:
		data, err := readFixedSize(reader, size, 8)
		if err != nil {
			return -1, err
		}
		err = handler.HandleInteger(id, convertBytesToSignedInt(data), info)
		if err != nil {
			return -1, err
		}
	case floatType:
		if size != 0 && size != 4 && size != 8 {
			return -1, malformedError("float element %s has unsupported size %d", NameForElementID(id), size)
		}
		data, err := readExact(reader, size)
		if err != nil {
			return -1, err
		}
		var value float64
		switch size {
		case 4:
			value = float64(math.Float32frombits(binary.BigEndian.Uint32(data)))
		case 8:
			value = math.Float64frombits(binary.BigEndian.Uint64(data))
		}
		err = handler.HandleFloat(id, value, info)
		if err != nil {
			return -1, err
		}
	case dateType:
		if size != 0 && size != 8 {
			return -1, malformedError("date element %s has unsupported size %d", NameForElementID(id), size)
		}
		data, err := readExact(reader, size)
		if err != nil {
			return -1, err
		}
		err = handler.HandleDate(id, baseDate.Add(time.Duration(convertBytesToSignedInt(data))), info)
		if err != nil {
			return -1, err
		}
	case binaryType:
		data, err := readData(reader, size)
		if err != nil {
			return -1, err
		}
		err = handler.HandleBinary(id, data, info)
		if err != nil {
			return -1, err
		}
	case stringType, utf8Type:
		data, err := readData(reader, size)
		if err != nil {
			return -1, err
		}
		err = handler.HandleString(id, string(unpadString(data)), info)
		if err != nil {
			return -1, err
		}
	case unknownElementType:
		// An ID the table does not know is still a valid EBML element: skip
		// its declared payload without producing a callback.
		if err := skipBytes(reader, size); err != nil {
			return -1, err
		}
	}
	return sizeCount + size, nil
}

// checkParentBound verifies that a known-size element's data stays inside the
// declared end of its known-size parent. A crossing child is a structural
// error, detected before any payload is read.
func checkParentBound(dataOffset, size, parentEnd int64, id ElementID, elementOffset int64) error {
	if parentEnd < 0 {
		return nil
	}
	end := dataOffset + size
	if end < dataOffset {
		return malformedError("element %s at offset %d has an overflowing size %d", NameForElementID(id), elementOffset, size)
	}
	if end > parentEnd {
		return malformedError("element %s at offset %d (data ends at %d) crosses parent end %d",
			NameForElementID(id), elementOffset, end, parentEnd)
	}
	return nil
}

// Gives the human-readable name for the given element ID.
func NameForElementID(id ElementID) string {
	name, ok := elementNames[id]
	if !ok {
		return fmt.Sprintf("UNKNOWN:%x", id)
	}
	return name
}

////////////////////////////////////////////////////////////////////////////////
// Utility
////////////////////////////////////////////////////////////////////////////////

var baseDate = time.Date(2001, time.January, 1, 0, 0, 0, 0, time.UTC)

// readExact reads exactly size bytes. A short read (EOF before all bytes were
// available) is reported as io.ErrUnexpectedEOF so callers can classify
// truncation with errors.Is.
func readExact(reader io.Reader, size int64) ([]byte, error) {
	if size < 0 {
		return nil, malformedError("negative data size %d", size)
	}
	data := make([]byte, int(size))
	if _, err := io.ReadFull(reader, data); err != nil {
		return nil, truncatedError("element data truncated: declared %d bytes", size)
	}
	return data, nil
}

// readFixedSize reads a fixed-width numeric/date value and rejects widths
// larger than max before allocating or reading.
func readFixedSize(reader io.Reader, size, max int64) ([]byte, error) {
	if size > max {
		return nil, malformedError("integer element data is %d bytes, maximum is %d", size, max)
	}
	return readExact(reader, size)
}

// readData reads and returns size bytes of variable-length element data.
// Small payloads are read into a single allocation; large ones are
// accumulated in chunks so that an absurd declared size on a short stream
// cannot trigger a giant upfront allocation.
func readData(reader io.Reader, size int64) ([]byte, error) {
	if size < 0 {
		return nil, malformedError("negative data size %d", size)
	}
	if size <= 64*1024 {
		return readExact(reader, size)
	}
	var buf bytes.Buffer
	chunk := make([]byte, 32*1024)
	remaining := size
	for remaining > 0 {
		want := len(chunk)
		if int64(want) > remaining {
			want = int(remaining)
		}
		n, err := io.ReadFull(reader, chunk[:want])
		buf.Write(chunk[:n])
		remaining -= int64(n)
		if err != nil {
			return nil, truncatedError("element data truncated: declared %d bytes", size)
		}
	}
	return buf.Bytes(), nil
}

// skipBytes discards exactly size bytes. Seekable readers (including the
// parser's buffered reader) use seeking; otherwise the bytes are read and
// discarded. A short skip is reported as io.ErrUnexpectedEOF.
func skipBytes(reader io.Reader, size int64) error {
	if size < 0 {
		return malformedError("negative skip size %d", size)
	}
	if seeker, ok := reader.(io.Seeker); ok {
		if _, err := seeker.Seek(size, io.SeekCurrent); err != nil {
			return err
		}
		return nil
	}
	_, err := io.CopyN(io.Discard, reader, size)
	if err != nil {
		if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
			return truncatedError("skip truncated: declared %d bytes", size)
		}
		return err
	}
	return nil
}

func convertBytesToSignedInt(data []byte) int64 {
	if len(data) == 0 {
		return 0
	}
	if data[0] >= 0x80 {
		result := make([]byte, len(data))
		for i := range data {
			result[i] = ^data[i]
		}
		return -(int64(binary.BigEndian.Uint64(pad(result, 8))) + 1)
	} else {
		return int64(binary.BigEndian.Uint64(pad(data, 8)))
	}
}

func pad(b []byte, size int) []byte {
	if len(b) == size {
		return b
	}
	if len(b) > size {
		// Fixed-width decoding only needs the low `size` bytes; never index
		// past the end of an untrusted value.
		return b[len(b)-size:]
	}
	tmp := make([]byte, size)
	copy(tmp[size-len(b):], b)
	return tmp
}

func unpadString(b []byte) []byte {
	for i := len(b) - 1; i >= 0; i-- {
		if b[i] != 0x0 {
			return b[:i+1]
		}
	}
	return b[0:0]
}

////////////////////////////////////////////////////////////////////////////////

// A handler that does nothing (but recurses into master elements).
// Can be embedded into other handler struct to avoid implementing all callbacks.
type DefaultHandler struct{}

// Returns `true` (recurses into the master element)
func (h DefaultHandler) HandleMasterBegin(id ElementID, info ElementInfo) (bool, error) {
	return true, nil
}

func (h DefaultHandler) HandleMasterEnd(id ElementID, info ElementInfo) error {
	return nil
}

func (h DefaultHandler) HandleString(id ElementID, value string, info ElementInfo) error {
	return nil
}

func (h DefaultHandler) HandleInteger(id ElementID, value int64, info ElementInfo) error {
	return nil
}

func (h DefaultHandler) HandleFloat(id ElementID, value float64, info ElementInfo) error {
	return nil
}

func (h DefaultHandler) HandleDate(id ElementID, value time.Time, info ElementInfo) error {
	return nil
}

func (h DefaultHandler) HandleBinary(id ElementID, value []byte, info ElementInfo) error {
	return nil
}
