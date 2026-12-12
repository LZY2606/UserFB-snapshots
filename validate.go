package prefetch

// Structural validation for SCCA prefetch documents.
//
// The generated profile accessors silently turn read errors into zero
// values, so a truncated or overwritten file can parse into a result full
// of empty strings. These checks validate every offset and count the
// parser relies on against the actual document length before any field is
// extracted. A damaged file therefore produces an error instead of a
// plausible looking but empty result.

import (
	"encoding/binary"
	"io"
)

const (
	sccaHeaderSize = 84
	mamHeaderSize  = 8

	fileInfoOffset = 84

	// The first table starts at a fixed offset for each format. The
	// generated struct Size() values are only nominal: for versions 26 and
	// later the metrics array begins at 304, inside the nominal 224 byte
	// file information structure.
	fileInfoEndV17 = 152
	fileInfoEndV23 = 240
	fileInfoEndV30 = 304

	fileInfoSizeV17 = 68
	fileInfoSizeV23 = 156
	fileInfoSizeV30 = 224

	metricSizeV17 = 20
	metricSizeV30 = 32

	// Trace chain entries are 12 bytes on versions 17/23 and 8 bytes on
	// versions 26 and later.
	traceEntrySizeLegacy = 12
	traceEntrySizeV30    = 8

	// Counts in these structures describe objects inside a single small
	// file. The limits reject corrupted count fields before they can turn
	// into large allocations.
	maxFileMetrics = 1_000_000
	maxVolumes     = 64
	// Upper bound on the number of directory strings inside one volume
	// array; only used to stop a corrupted count field from driving an
	// arbitrarily long walk.
	maxDirectoryStrings = 100_000
)

func le32At(b []byte, off int) uint32 {
	return binary.LittleEndian.Uint32(b[off:])
}

// sccaLayout holds the fields needed to validate a document independently
// of how the bytes are sourced.
type sccaLayout struct {
	version            uint32
	documentSize       uint32
	metricsOffset      uint32
	numberOfMetrics    uint32
	traceOffset        uint32
	numberOfTraces     uint32
	filenameOffset     uint32
	filenameSize       uint32
	volumeOffset       uint32
	numberOfVolumes    uint32
	volumeSize         uint32
	executablePathOff  uint32
	executablePathSize uint32
}

// validateSCCABody validates a fully buffered SCCA document.
func validateSCCABody(data []byte) error {
	if len(data) < sccaHeaderSize {
		return errPrefetchTruncated
	}
	if string(data[4:8]) != "SCCA" {
		return errPrefetchCorrupt
	}

	layout := sccaLayout{
		version:      le32At(data, 0),
		documentSize: le32At(data, 12),
	}
	if err := validateExecutableName(data); err != nil {
		return err
	}

	var infoSize, infoEnd, metricEntrySize int
	hasExecutablePath := false
	switch layout.version {
	case 17:
		infoSize, infoEnd, metricEntrySize = fileInfoSizeV17, fileInfoEndV17, metricSizeV17
	case 23:
		infoSize, infoEnd, metricEntrySize = fileInfoSizeV23, fileInfoEndV23, metricSizeV30
	case 26, 30, 31:
		infoSize, infoEnd, metricEntrySize = fileInfoSizeV30, fileInfoEndV30, metricSizeV30
		hasExecutablePath = true
	default:
		return errPrefetchCorrupt
	}

	if fileInfoOffset+infoSize > len(data) {
		return errPrefetchTruncated
	}
	fi := data[fileInfoOffset:]
	layout.metricsOffset = le32At(fi, 0)
	layout.numberOfMetrics = le32At(fi, 4)
	layout.traceOffset = le32At(fi, 8)
	layout.numberOfTraces = le32At(fi, 12)
	layout.filenameOffset = le32At(fi, 16)
	layout.filenameSize = le32At(fi, 20)
	layout.volumeOffset = le32At(fi, 24)
	layout.numberOfVolumes = le32At(fi, 28)
	layout.volumeSize = le32At(fi, 32)
	if hasExecutablePath {
		layout.executablePathOff = le32At(fi, 128)
		layout.executablePathSize = le32At(fi, 132)
	}

	if err := checkLayout(&layout, uint32(len(data)), uint32(infoEnd)); err != nil {
		return err
	}

	// Read the metrics array and check every filename reference against
	// the string table. This is the check that catches zero filled tails:
	// surviving metrics reference strings past the truncated table.
	nameOffField, nameLenField := metricNameFieldOffsets(layout.version)
	metricsEnd := layout.metricsOffset +
		layout.numberOfMetrics*uint32(metricEntrySize)
	metrics := data[layout.metricsOffset:metricsEnd]
	for i := uint32(0); i < layout.numberOfMetrics; i++ {
		entry := metrics[i*uint32(metricEntrySize):]
		nameOff := le32At(entry, nameOffField)
		nameLen := le32At(entry, nameLenField)
		if err := checkFilenameRef(&layout, uint32(len(data)), nameOff, nameLen); err != nil {
			return err
		}
	}

	// A zero filled tail leaves the volume device path empty; the
	// structural checks alone cannot see that, so inspect its content.
	return checkFirstVolumeContent(data, &layout)
}

// validateSCCAStream validates a document accessed only through ReadAt,
// without buffering the whole file.
func validateSCCAStream(reader io.ReaderAt) error {
	// Check the signature with the smallest possible read first so a short
	// non prefetch blob keeps the classic bad signature error.
	signature := make([]byte, 8)
	if err := readAtFull(reader, signature, 0); err != nil {
		return err
	}
	if string(signature[4:8]) != "SCCA" {
		return errBadSignature
	}

	header := make([]byte, sccaHeaderSize)
	if err := readAtFull(reader, header, 0); err != nil {
		return err
	}
	if err := validateExecutableName(header); err != nil {
		return err
	}

	layout := sccaLayout{
		version:      le32At(header, 0),
		documentSize: le32At(header, 12),
	}

	var infoSize, infoEnd, metricEntrySize int
	hasExecutablePath := false
	switch layout.version {
	case 17:
		infoSize, infoEnd, metricEntrySize = fileInfoSizeV17, fileInfoEndV17, metricSizeV17
	case 23:
		infoSize, infoEnd, metricEntrySize = fileInfoSizeV23, fileInfoEndV23, metricSizeV30
	case 26, 30, 31:
		infoSize, infoEnd, metricEntrySize = fileInfoSizeV30, fileInfoEndV30, metricSizeV30
		hasExecutablePath = true
	default:
		return errPrefetchCorrupt
	}

	if layout.documentSize == 0 || layout.documentSize > maxUncompressedSize {
		return errPrefetchCorrupt
	}

	// Probe the last declared byte before allocating any table sized
	// buffer. A truncated file fails here while still tiny in memory.
	probe := make([]byte, 1)
	if err := readAtFull(reader, probe, int64(layout.documentSize-1)); err != nil {
		return err
	}

	info := make([]byte, infoSize)
	if err := readAtFull(reader, info, fileInfoOffset); err != nil {
		return err
	}
	layout.metricsOffset = le32At(info, 0)
	layout.numberOfMetrics = le32At(info, 4)
	layout.traceOffset = le32At(info, 8)
	layout.numberOfTraces = le32At(info, 12)
	layout.filenameOffset = le32At(info, 16)
	layout.filenameSize = le32At(info, 20)
	layout.volumeOffset = le32At(info, 24)
	layout.numberOfVolumes = le32At(info, 28)
	layout.volumeSize = le32At(info, 32)
	if hasExecutablePath {
		layout.executablePathOff = le32At(info, 128)
		layout.executablePathSize = le32At(info, 132)
	}

	if err := checkLayout(&layout, layout.documentSize, uint32(infoEnd)); err != nil {
		return err
	}

	// Check every filename reference directly against the stream. One
	// reusable entry sized buffer keeps the validation footprint constant
	// regardless of the metric count.
	nameOffField, nameLenField := metricNameFieldOffsets(layout.version)
	entryBuf := make([]byte, metricEntrySize)
	for i := uint32(0); i < layout.numberOfMetrics; i++ {
		entry := layout.metricsOffset + i*uint32(metricEntrySize)
		if err := readAtFull(reader, entryBuf, int64(entry)); err != nil {
			return err
		}
		if err := checkFilenameRef(
			&layout, layout.documentSize,
			le32At(entryBuf, nameOffField), le32At(entryBuf, nameLenField)); err != nil {
			return err
		}
	}

	// A zero filled tail leaves the volume device path empty; the
	// structural checks alone cannot see that, so inspect its content.
	return checkFirstVolumeContentStream(reader, &layout)
}

// metricNameFieldOffsets returns the in-entry offsets of the filename
// offset and length fields for the metric entry version.
func metricNameFieldOffsets(version uint32) (int, int) {
	if version == 17 {
		return 8, 12
	}
	return 12, 16
}

// checkLayout performs the offset and count arithmetic shared by both
// entry points. firstTableEnd is the absolute offset where the first table
// must begin (152, 240 or 304 depending on the format).
func checkLayout(layout *sccaLayout, bodyLen uint32, firstTableEnd uint32) error {
	if layout.documentSize != bodyLen {
		return errPrefetchCorrupt
	}
	if layout.numberOfMetrics == 0 || layout.numberOfMetrics > maxFileMetrics {
		return errPrefetchCorrupt
	}
	if layout.numberOfVolumes == 0 || layout.numberOfVolumes > maxVolumes {
		return errPrefetchCorrupt
	}

	if layout.metricsOffset < firstTableEnd {
		return errPrefetchCorrupt
	}

	metricsEnd, overflow := saturatingMulAdd(
		layout.metricsOffset, layout.numberOfMetrics,
		metricSizeForLayout(layout))
	if overflow || metricsEnd > bodyLen {
		return errPrefetchCorrupt
	}

	traceEnd, overflow := saturatingMulAdd(
		layout.traceOffset, layout.numberOfTraces,
		traceSizeForLayout(layout))
	if overflow || traceEnd > bodyLen || layout.traceOffset < metricsEnd {
		return errPrefetchCorrupt
	}

	filenameEnd, overflow := saturatingAdd(layout.filenameOffset, layout.filenameSize)
	if overflow || filenameEnd > bodyLen ||
		layout.filenameSize == 0 || layout.filenameOffset < traceEnd {
		return errPrefetchCorrupt
	}

	volumeEnd, overflow := saturatingAdd(layout.volumeOffset, layout.volumeSize)
	if overflow || layout.volumeSize == 0 ||
		layout.volumeOffset < filenameEnd || volumeEnd > bodyLen {
		return errPrefetchCorrupt
	}

	if layout.executablePathSize >= 4 {
		end, overflow := saturatingAdd(
			layout.executablePathOff, layout.executablePathSize)
		if overflow || end > bodyLen {
			return errPrefetchCorrupt
		}
	}
	return nil
}

// checkFirstVolumeContent validates the device path stored in the first
// volume information entry. A real entry always carries a non empty
// UTF-16 volume path; a zero filled tail leaves both its offset and length
// at zero, which the structural checks above cannot distinguish from a
// valid entry.
func checkFirstVolumeContent(data []byte, layout *sccaLayout) error {
	entry := data[layout.volumeOffset:]
	if len(entry) < 40 || int(layout.volumeSize) < 40 {
		return errPrefetchCorrupt
	}
	pathOffset := le32At(entry, 0)
	pathLength := le32At(entry, 4)
	if err := checkVolumePath(entry, layout.volumeSize, pathOffset, pathLength); err != nil {
		return err
	}
	if err := checkVolumeTerminator(entry, layout.volumeSize, pathOffset, pathLength); err != nil {
		return err
	}
	return checkDirectoryStrings(entry, layout.volumeSize)
}

// checkDirectoryStrings validates the block of length prefixed UTF-16
// directory strings stored inside the volume array. Each record is a
// uint16 character count followed by the characters and a NUL terminator.
// A zero filled tail leaves the first length (or the first character) at
// zero, which the structural layout checks cannot detect.
func checkDirectoryStrings(entry []byte, volumeSize uint32) error {
	blockOffset := le32At(entry, 28)
	stringCount := le32At(entry, 32)
	if stringCount == 0 || stringCount > maxDirectoryStrings ||
		blockOffset < 40 || blockOffset >= volumeSize {
		return errPrefetchCorrupt
	}
	return checkDirectoryStringsBlock(entry[blockOffset:volumeSize], stringCount)
}

func checkFirstVolumeContentStream(reader io.ReaderAt, layout *sccaLayout) error {
	if layout.volumeSize < 40 {
		return errPrefetchCorrupt
	}
	header := make([]byte, 40)
	if err := readAtFull(reader, header, int64(layout.volumeOffset)); err != nil {
		return err
	}
	pathOffset := le32At(header, 0)
	pathLength := le32At(header, 4)
	if pathLength == 0 || pathOffset < 40 {
		return errPrefetchCorrupt
	}
	byteLength, overflow := saturatingAdd(pathLength, pathLength)
	if overflow {
		return errPrefetchCorrupt
	}
	pathEnd, overflow := saturatingAdd(pathOffset, byteLength)
	if overflow || pathEnd > layout.volumeSize || pathLength > layout.volumeSize/2 {
		return errPrefetchCorrupt
	}
	path := make([]byte, byteLength)
	if err := readAtFull(reader, path,
		int64(layout.volumeOffset)+int64(pathOffset)); err != nil {
		return err
	}
	if err := checkVolumePathBytes(path); err != nil {
		return err
	}

	// Verify the UTF-16 NUL terminator when it fits inside the entry.
	if termOff, ok := saturatingAdd(pathOffset, byteLength); ok && termOff+2 <= layout.volumeSize {
		var terminator [2]byte
		if err := readAtFull(reader, terminator[:],
			int64(layout.volumeOffset)+int64(termOff)); err != nil {
			return err
		}
		if terminator[0] != 0 || terminator[1] != 0 {
			return errPrefetchCorrupt
		}
	}

	// Validate the length prefixed directory string block. It may run to
	// the end of the volume array, so only the region after its offset is
	// buffered.
	blockOffset := le32At(header, 28)
	stringCount := le32At(header, 32)
	if stringCount == 0 || stringCount > maxDirectoryStrings ||
		blockOffset < 40 || blockOffset >= layout.volumeSize {
		return errPrefetchCorrupt
	}
	block := make([]byte, layout.volumeSize-blockOffset)
	if err := readAtFull(reader, block,
		int64(layout.volumeOffset)+int64(blockOffset)); err != nil {
		return err
	}
	return checkDirectoryStringsBlock(block, stringCount)
}

// checkDirectoryStringsBlock is the stream counterpart of
// checkDirectoryStrings: the buffer starts at the block offset and the
// walk is bounded by its own length.
func checkDirectoryStringsBlock(block []byte, stringCount uint32) error {
	pos := 0
	for i := uint32(0); i < stringCount; i++ {
		if pos+2 > len(block) {
			return errPrefetchCorrupt
		}
		charCount := int(uint16(block[pos]) | uint16(block[pos+1])<<8)
		recordEnd := pos + 2 + charCount*2 + 2
		if charCount == 0 || recordEnd > len(block) {
			return errPrefetchCorrupt
		}
		for c := 0; c < charCount; c++ {
			lo := block[pos+2+c*2]
			hi := block[pos+2+c*2+1]
			if hi != 0 || lo < 0x20 || lo > 0x7e {
				return errPrefetchCorrupt
			}
		}
		if block[recordEnd-2] != 0 || block[recordEnd-1] != 0 {
			return errPrefetchCorrupt
		}
		pos = recordEnd
	}
	return nil
}

func checkVolumePath(entry []byte, volumeSize, pathOffset, pathLength uint32) error {
	if pathLength == 0 || pathOffset < 40 {
		return errPrefetchCorrupt
	}
	byteLength, overflow := saturatingAdd(pathLength, pathLength)
	if overflow {
		return errPrefetchCorrupt
	}
	pathEnd, overflow := saturatingAdd(pathOffset, byteLength)
	if overflow || pathEnd > volumeSize || pathLength > volumeSize/2 {
		return errPrefetchCorrupt
	}
	return checkVolumePathBytes(entry[pathOffset:pathEnd])
}

func checkVolumePathBytes(path []byte) error {
	// The path starts with a printable ASCII character ('\' in practice).
	if len(path) < 2 || path[0] == 0 || path[1] != 0 {
		return errPrefetchCorrupt
	}
	return nil
}

// checkVolumeTerminator verifies the UTF-16 NUL terminator that follows
// the declared path length, when it fits inside the volume entry.
func checkVolumeTerminator(entry []byte, volumeSize, pathOffset, pathLength uint32) error {
	termOff, overflow := saturatingAdd(pathOffset, pathLength*2)
	if overflow || termOff+2 > volumeSize {
		return nil
	}
	if entry[termOff] != 0 || entry[termOff+1] != 0 {
		return errPrefetchCorrupt
	}
	return nil
}

func metricSizeForLayout(layout *sccaLayout) uint32 {
	if layout.version == 17 {
		return metricSizeV17
	}
	return metricSizeV30
}

func traceSizeForLayout(layout *sccaLayout) uint32 {
	if layout.version == 17 || layout.version == 23 {
		return traceEntrySizeLegacy
	}
	return traceEntrySizeV30
}

// checkFilenameRef verifies one metric's UTF-16 string reference. The
// length field counts code units, hence the factor of two.
func checkFilenameRef(layout *sccaLayout, bodyLen uint32, nameOff, nameLen uint32) error {
	if nameLen == 0 || nameLen > bodyLen/2 {
		return errPrefetchCorrupt
	}
	byteLen := nameLen * 2
	end, overflow := saturatingAdd(nameOff, byteLen)
	if overflow {
		return errPrefetchCorrupt
	}
	tableEnd, overflow := saturatingAdd(layout.filenameOffset, layout.filenameSize)
	if overflow {
		return errPrefetchCorrupt
	}
	start, overflow := saturatingAdd(layout.filenameOffset, nameOff)
	if overflow || start > tableEnd || end > layout.filenameSize {
		return errPrefetchCorrupt
	}
	return nil
}

// validateExecutableName verifies that the UTF-16 name in the header is
// terminated inside the header and only contains printable ASCII.
func validateExecutableName(data []byte) error {
	const nameStart = 16
	const nameEnd = sccaHeaderSize - 4 // hash field starts at offset 76
	terminated := false
	for off := nameStart; off+1 < nameEnd; off += 2 {
		lo := data[off]
		hi := data[off+1]
		if lo == 0 && hi == 0 {
			terminated = true
			break
		}
		if hi != 0 || lo < 0x20 || lo > 0x7e {
			return errPrefetchCorrupt
		}
	}
	if !terminated {
		return errPrefetchCorrupt
	}
	return nil
}

func saturatingAdd(a, b uint32) (uint32, bool) {
	sum := a + b
	if sum < a {
		return 0, true
	}
	return sum, false
}

func saturatingMulAdd(base, count, itemSize uint32) (uint32, bool) {
	hi, lo := mul64(count, itemSize)
	if hi != 0 {
		return 0, true
	}
	return saturatingAdd(base, uint32(lo))
}

func mul64(a, b uint32) (hi, lo uint32) {
	value := uint64(a) * uint64(b)
	return uint32(value >> 32), uint32(value)
}
