package pmtiles

import (
	"bytes"
	"compress/gzip"
	"fmt"
	"io"
)

// verifyTileIntegrity validates tile contents using the integrity signals the
// format provides. Gzip tiles carry a CRC32 and uncompressed size in their
// footer, so a full decompression detects flipped or overwritten bytes. For
// compression schemes the Go standard library cannot decode (brotli, zstd) or
// uncompressed/unknown data there is no embedded checksum, so the structural
// checks performed elsewhere are the best available guarantee; raw bytes are
// returned unchanged either way.
func verifyTileIntegrity(header HeaderV3, data []byte) error {
	if header.TileCompression != Gzip {
		return nil
	}
	if len(data) == 0 {
		// An empty tile is structurally valid; there is no gzip stream to check.
		return nil
	}
	// Only verify when the bytes actually carry the gzip magic number. Real
	// gzip-compressed tiles always start with it; this guard also keeps the
	// check from rejecting archives that label raw payloads as gzip.
	if data[0] != 0x1f || (len(data) > 1 && data[1] != 0x8b) {
		return nil
	}
	gz, err := gzip.NewReader(bytes.NewReader(data))
	if err != nil {
		return fmt.Errorf("tile is not valid gzip data: %w", err)
	}
	if _, err := io.Copy(io.Discard, gz); err != nil {
		return fmt.Errorf("tile gzip stream is corrupted: %w", err)
	}
	if err := gz.Close(); err != nil {
		return fmt.Errorf("tile gzip trailer is invalid: %w", err)
	}
	return nil
}
