package prefetch

// References from
// https://github.com/libyal/libscca/blob/master/documentation/Windows%20Prefetch%20File%20(PF)%20format.asciidoc

import (
	"bytes"
	"fmt"
	"io"
	"os"
	"time"
)

// LoadPrefetch parses a Windows prefetch file. The reader may be an open
// file, an in memory byte buffer or any offset based stream whose total
// length is not known. Damaged, truncated or internally inconsistent files
// produce an error instead of a partially populated result.
func LoadPrefetch(reader io.ReaderAt) (*PrefetchInfo, error) {
	// Defensive guard: every code path below uses bounds checked helpers,
	// but a panic from an unexpected reader implementation must never take
	// down a batch scan process.
	result, err := loadPrefetch(reader)
	if err != nil {
		return nil, err
	}
	return result, nil
}

func loadPrefetch(reader io.ReaderAt) (info *PrefetchInfo, err error) {
	defer func() {
		if r := recover(); r != nil {
			err = fmt.Errorf("prefetch: failed to parse file: %v", r)
			info = nil
		}
	}()

	reader = boundedReaderAt{reader: reader}

	header := make([]byte, mamHeaderSize)
	if err := readAtFull(reader, header, 0); err != nil {
		return nil, err
	}

	if string(header[0:4]) == "MAM\x04" {
		return loadCompressed(reader, le32At(header, 4))
	}

	// Uncompressed SCCA document. Validate it through the same reader the
	// caller supplied: file, byte buffer and length unknown streams all
	// support ReadAt and the validator only needs bounded reads.
	if err := validateSCCAStream(reader); err != nil {
		return nil, err
	}
	return parseSCCA(reader)
}

// loadCompressed handles a MAM wrapped (Windows 10/11 compressed) document.
// The compressed payload is loaded in bounded blocks up to the declared
// uncompressed size (compression can only shrink the data), so a corrupted
// size field cannot trigger a large allocation on a short stream.
func loadCompressed(reader io.ReaderAt, uncompressedSize uint32) (*PrefetchInfo, error) {
	if uncompressedSize == 0 || uncompressedSize > maxUncompressedSize {
		return nil, errPrefetchCorrupt
	}

	payload, err := loadRange(reader, mamHeaderSize, int(uncompressedSize))
	if err != nil {
		return nil, err
	}
	if len(payload) < minimumCompressedInput(int(uncompressedSize)) ||
		int(uncompressedSize) > maxDecompressRatio*len(payload) {
		return nil, errPrefetchCorrupt
	}

	decompressed, err := LZXpressHuffmanDecompressWithFallback(
		payload, int(uncompressedSize))
	if err != nil {
		return nil, err
	}
	if len(decompressed) != int(uncompressedSize) {
		return nil, errPrefetchCorrupt
	}

	bodyReader := &byteReader{data: decompressed}
	if err := validateSCCABody(decompressed); err != nil {
		return nil, err
	}
	return parseSCCA(bodyReader)
}

// parseSCCA extracts the public PrefetchInfo from an already validated
// SCCA document. The accessors are the generated profile methods, so field
// semantics stay identical to the original implementation.
func parseSCCA(reader io.ReaderAt) (*PrefetchInfo, error) {
	profile := NewPrefetchProfile()
	sccaHeader := profile.SCCAHeader(reader, 0)

	if sccaHeader.Signature() != "SCCA" {
		return nil, errBadSignature
	}

	self := &PrefetchInfo{
		Executable: sccaHeader.Executable(),
		FileSize:   sccaHeader.FileSize(),
		Hash:       fmt.Sprintf("0x%08X", sccaHeader.Hash()),
		Version:    sccaHeader.Version().Name,
	}

	switch self.Version {

	case "WinXP":
		fileInfo := profile.FileInformationXP(
			sccaHeader.Reader,
			sccaHeader.Offset+int64(sccaHeader.Size()))

		self.LastRunTimes = append(self.LastRunTimes, fileInfo.LastRunTime().Time)
		self.FilesAccessed = fileInfo.Filenames()
		self.RunCount = fileInfo.RunCount()

	case "Vista":
		fileInfo := profile.FileInformationVista(
			sccaHeader.Reader,
			sccaHeader.Offset+int64(sccaHeader.Size()))

		self.LastRunTimes = append(self.LastRunTimes, fileInfo.LastRunTime().Time)
		self.FilesAccessed = fileInfo.Filenames()
		self.RunCount = fileInfo.RunCount()

	case "Unknown", "Win11", "Win10", "Win8.1":
		fileInfo := profile.FileInformationWin10(
			sccaHeader.Reader,
			sccaHeader.Offset+int64(sccaHeader.Size()))

		for _, lastRun := range fileInfo.LastRunTimes() {
			if lastRun.After(time.Now()) {
				continue
			}
			self.LastRunTimes = append(self.LastRunTimes, lastRun.Time)
		}

		self.FilesAccessed = fileInfo.Filenames()
		self.RunCount = fileInfo.RunCount1()
		if self.RunCount == 0 {
			self.RunCount = fileInfo.RunCount2()
		}
		switch self.Version {
		case "Win10", "Win11", "Unknown":
			self.Path = fileInfo.ExecutablePath()
		}
	}

	return self, nil
}

// Compile time guarantees that the standard in memory wrappers keep working
// as ReaderAt inputs.
var (
	_ io.ReaderAt = (*bytes.Reader)(nil)
	_ io.ReaderAt = (*os.File)(nil)
)
