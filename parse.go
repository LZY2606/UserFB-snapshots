package prefetch

// Output extraction for validated SCCA documents.
//
// The documents reach this point only after structural validation, so the
// readers cannot return short data here. The extractors read each string
// table once and decode UTF-16 into reused scratch buffers, which removes
// the per filename byte and uint16 allocations of the generic generated
// parsers while producing identical strings.

import (
	"io"
	"unicode/utf16"
	"unicode/utf8"
)

// readFilenames reads the whole UTF-16 string table once and resolves every
// metric reference against it. metricSize is 20 for version 17 and 32 for
// the later versions. The filename offset and length fields sit at
// different positions in the two entry layouts, so their offsets are passed
// in explicitly.
func readFilenames(reader io.ReaderAt, tableOffset uint32, tableSize uint32,
	metricsOffset uint32, count uint32, metricSize int,
	nameFieldOffset int, nameLengthOffset int,
) ([]string, error) {
	table := make([]byte, tableSize)
	if err := readAtFull(reader, table, int64(tableOffset)); err != nil {
		return nil, err
	}

	result := make([]string, 0, count)
	// The scratch only needs to hold one filename at a time, because each
	// decoded string copies its own memory. Start small and let it grow for
	// the occasional unusually long name rather than sizing it to the whole
	// string table.
	runes := make([]rune, 0, 256)
	for i := uint32(0); i < count; i++ {
		entry := metricsOffset + i*uint32(metricSize)
		nameOff := ParseUint32(reader, int64(entry)+int64(nameFieldOffset))
		nameLen := ParseUint32(reader, int64(entry)+int64(nameLengthOffset))

		byteLen := int(nameLen) * 2
		start := int(nameOff)
		if start < 0 || start+byteLen > len(table) {
			return nil, errPrefetchCorrupt
		}
		result = append(result, decodeUTF16(table[start:start+byteLen], runes[:0]))
	}
	return result, nil
}

func (self *FileInformationWin10) Filenames() []string {
	names, err := readFilenames(
		self.Reader,
		self.FilenameOffset(), self.FilenameSize(),
		self.FileMetricsOffset(), self.NumberOfFileMetrics(),
		metricSizeV30, 12, 16)
	if err != nil {
		return nil
	}
	return names
}

func (self *FileInformationVista) Filenames() []string {
	names, err := readFilenames(
		self.Reader,
		self.FilenameOffset(), self.FilenameSize(),
		self.FileMetricsOffset(), self.NumberOfFileMetrics(),
		metricSizeV30, 12, 16)
	if err != nil {
		return nil
	}
	return names
}

func (self *FileInformationXP) Filenames() []string {
	names, err := readFilenames(
		self.Reader,
		self.FilenameOffset(), self.FilenameSize(),
		self.FileMetricsOffset(), self.NumberOfFileMetrics(),
		metricSizeV17, 8, 12)
	if err != nil {
		return nil
	}
	return names
}

// ExecutablePath decodes the optional Win10 executable path without the
// generic parser's intermediate byte and uint16 allocations.
func (self *FileInformationWin10) ExecutablePath() string {
	size := self.ExecutablePathSize()
	// size seems to be always 4 bytes larger than the actual path.
	if size < 4 {
		return ""
	}
	size -= 4
	if size == 0 || size > 4000000 {
		return ""
	}
	data := make([]byte, size)
	if err := readAtFull(self.Reader, data, int64(self.ExecutablePathOffset())); err != nil {
		return ""
	}
	return decodeUTF16(data, make([]rune, 0, size/2+1))
}

// decodeUTF16 converts a UTF-16 little endian byte slice to a string. The
// runes slice is reused as scratch space; the returned string owns its own
// memory. Behaviour matches unicode/utf16.Decode, including the byte order
// mark stripping and RuneError replacement of the original helper.
func decodeUTF16(b []byte, runes []rune) string {
	if len(b) < 2 {
		return ""
	}

	order := uint16(0x0100) // little endian marker: high byte then low byte
	if b[0] == 0xff && b[1] == 0xfe {
		order = 0x0001 // big endian
		b = b[2:]
	} else if b[0] == 0xfe && b[1] == 0xff {
		b = b[2:]
	}

	runes = runes[:0]
	i := 0
	for i+1 < len(b) {
		var r uint16
		if order == 0x0100 {
			r = uint16(b[i]) | uint16(b[i+1])<<8
		} else {
			r = uint16(b[i])<<8 | uint16(b[i+1])
		}

		if utf16.IsSurrogate(rune(r)) && i+3 < len(b) {
			var r2 uint16
			if order == 0x0100 {
				r2 = uint16(b[i+2]) | uint16(b[i+3])<<8
			} else {
				r2 = uint16(b[i+2])<<8 | uint16(b[i+3])
			}
			if combined := utf16.DecodeRune(rune(r), rune(r2)); combined != utf8.RuneError {
				runes = append(runes, combined)
				i += 4
				continue
			}
		}

		// Match unicode/utf16.Decode: isolated surrogates (and a lone
		// trailing byte) surface as RuneError.
		if utf16.IsSurrogate(rune(r)) {
			runes = append(runes, utf8.RuneError)
		} else {
			runes = append(runes, rune(r))
		}
		i += 2
	}
	if len(b)%2 == 1 {
		runes = append(runes, utf8.RuneError)
	}
	return string(runes)
}
