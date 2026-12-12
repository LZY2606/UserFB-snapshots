//go:build windows
// +build windows

package prefetch

import (
	"unsafe"

	"golang.org/x/sys/windows"
)

var (
	ntoskrnl              = windows.NewLazySystemDLL("ntdll.dll")
	RtlDecompressBufferEx = ntoskrnl.NewProc("RtlDecompressBufferEx")

	COMPRESSION_FORMAT_XPRESS_HUFF = uint16(0x0004)
)

// LZXpressHuffmanDecompressWithFallback validates the requested size before
// touching the Windows API: without the bounds a corrupted uncompressed
// size field would allocate a result and workspace buffer of that size.
func LZXpressHuffmanDecompressWithFallback(input []byte, outputSize int) ([]byte, error) {
	if outputSize <= 0 {
		return []byte{}, nil
	}
	if outputSize > maxUncompressedSize ||
		len(input) < minimumCompressedInput(outputSize) ||
		outputSize > maxDecompressRatio*len(input) {
		return nil, errXpressCorrupt
	}

	if len(input) == 0 {
		return nil, errXpressCorrupt
	}

	// For older windows, we fall back to the built in decompression.
	err := RtlDecompressBufferEx.Find()
	if err != nil {
		return LZXpressHuffmanDecompress(input, outputSize)
	}

	result := make([]byte, outputSize)
	finalSize := uint32(outputSize)

	workspace := make([]byte, outputSize*2)

	ret, _, _ := RtlDecompressBufferEx.Call(
		uintptr(COMPRESSION_FORMAT_XPRESS_HUFF),
		uintptr(unsafe.Pointer(&result[0])),
		uintptr(outputSize),
		uintptr(unsafe.Pointer(&input[0])),
		uintptr(len(input)),
		uintptr(unsafe.Pointer(&finalSize)),
		uintptr(unsafe.Pointer(&workspace[0])))
	if ret != 0 {
		// Fallback to the built in implementation on error.
		return LZXpressHuffmanDecompress(input, outputSize)
	}

	// The API must have produced exactly the declared size; a short result
	// indicates a damaged stream.
	if int(finalSize) != outputSize {
		return nil, errXpressCorrupt
	}

	// Return the decompressed buffer from the API.
	return result[:finalSize], nil
}
