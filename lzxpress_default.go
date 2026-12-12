//go:build !windows
// +build !windows

package prefetch

// Non windows systems fall back to the built in decompression. The size and
// ratio checks keep the fallback allocation bounded even when this function
// is called directly rather than through LoadPrefetch.
func LZXpressHuffmanDecompressWithFallback(input []byte, outputSize int) ([]byte, error) {
	if outputSize <= 0 {
		return []byte{}, nil
	}
	if outputSize > maxUncompressedSize ||
		len(input) < minimumCompressedInput(outputSize) ||
		outputSize > maxDecompressRatio*len(input) {
		return nil, errXpressCorrupt
	}
	return LZXpressHuffmanDecompress(input, outputSize)
}
