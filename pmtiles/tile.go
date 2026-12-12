package pmtiles

import (
	"bytes"
	"context"
	"fmt"
	"io"
)

// maxDirectoryDepth bounds the number of directory indirections followed while
// resolving one tile. PMTiles v3 directories are shallow; a chain longer than
// this indicates a corrupt or deliberately cyclic archive and must terminate
// with an error rather than loop forever.
const maxDirectoryDepth = 8

// initialReadBytes is the fixed size of the first range read. It covers the
// 127-byte header and, per the PMTiles layout, the whole root directory.
const initialReadBytes = 16384

// dirLocation identifies a directory section inside the archive.
type dirLocation struct {
	offset uint64
	length uint64
}

// TileFetcher resolves individual tiles from one archive. The header and root
// directory are fetched once and reused, and leaf directories are cached, so
// resolving many tiles from one fetcher issues the minimum number of range
// requests. Every read is length-checked and every parse is validated, which
// means truncated or corrupted archives produce errors instead of panics,
// silent empty output, or wrong bytes.
type TileFetcher struct {
	ctx    context.Context
	bucket Bucket
	key    string

	size   int64
	header HeaderV3

	rootDir []EntryV3
	leaves  map[dirLocation][]EntryV3

	// Requests and BytesRead count the storage traffic generated through
	// this fetcher. They are intended for diagnostics and tests.
	Requests  int64
	BytesRead int64
}

// NewTileFetcher opens an archive, reads and validates its header and root
// directory, and returns a fetcher ready to resolve tiles.
func NewTileFetcher(ctx context.Context, bucket Bucket, key string) (*TileFetcher, error) {
	f := &TileFetcher{
		ctx:    ctx,
		bucket: bucket,
		key:    key,
		leaves: make(map[dirLocation][]EntryV3),
	}

	if err := f.loadHeaderAndRoot(); err != nil {
		return nil, err
	}
	return f, nil
}

// totalSizeReader is implemented by range readers that know the total size of
// the underlying object. All bucket implementations in this package satisfy
// it, so the size is learned from the first range response without an extra
// round trip.
type totalSizeReader interface {
	io.ReadCloser
	TotalSize() int64
}

func (f *TileFetcher) countRead(n int64) {
	f.Requests++
	f.BytesRead += n
}

// loadHeaderAndRoot performs the single initial read, derives the archive
// size from the response, and parses plus validates the header and root.
func (f *TileFetcher) loadHeaderAndRoot() error {
	r, _, _, err := f.bucket.NewRangeReaderEtag(f.ctx, f.key, 0, initialReadBytes, "")
	if err != nil {
		return fmt.Errorf("failed to open archive %s: %w", f.key, err)
	}

	totalSize := int64(-1)
	if tsr, ok := r.(totalSizeReader); ok {
		totalSize = tsr.TotalSize()
	}

	b, readErr := readAllAndClose(r)
	f.countRead(int64(len(b)))
	if readErr != nil {
		return fmt.Errorf("failed to read header of %s: %w", f.key, readErr)
	}

	if totalSize < 0 {
		// Fallback for bucket implementations that cannot report size from a
		// range response; costs one metadata request.
		totalSize, err = archiveSize(f.ctx, f.bucket, f.key)
		if err != nil {
			return fmt.Errorf("failed to determine size of %s: %w", f.key, err)
		}
	}
	f.size = totalSize

	if int64(len(b)) > f.size {
		return fmt.Errorf("archive %s reports size %d but returned %d header bytes", f.key, f.size, len(b))
	}

	header, err := DeserializeHeader(b)
	if err != nil {
		return fmt.Errorf("failed to read header of %s: %w", f.key, err)
	}
	if err := ValidateHeader(header, f.size); err != nil {
		return fmt.Errorf("archive %s has an invalid header: %w", f.key, err)
	}
	f.header = header

	// The root directory lives inside the initial read by construction.
	rootEnd, overflow := checkedAdd(header.RootOffset, header.RootLength)
	if overflow || rootEnd > uint64(len(b)) {
		return fmt.Errorf("archive %s root directory extends beyond the initial read", f.key)
	}
	rootBytes := b[header.RootOffset:rootEnd]
	rootEntries, err := DeserializeEntriesChecked(rootBytes, header.InternalCompression)
	if err != nil {
		return fmt.Errorf("archive %s has a corrupted root directory: %w", f.key, err)
	}
	if err := validateEntries(rootEntries, header, true); err != nil {
		return fmt.Errorf("archive %s has an invalid root directory: %w", f.key, err)
	}
	f.rootDir = rootEntries
	return nil
}

// Header returns the validated archive header.
func (f *TileFetcher) Header() HeaderV3 { return f.header }

// Close releases the underlying bucket.
func (f *TileFetcher) Close() error { return f.bucket.Close() }

// GetTile resolves a single tile. found is false (with no error) only when the
// archive is valid but genuinely has no tile at z/x/y. Any corruption or I/O
// failure returns a non-nil error and no data.
func (f *TileFetcher) GetTile(z uint8, x uint32, y uint32) (data []byte, found bool, err error) {
	tileID := ZxyToID(z, x, y)

	entries := f.rootDir

	for depth := 0; ; depth++ {
		if depth > maxDirectoryDepth {
			return nil, false, fmt.Errorf("directory chain exceeds maximum depth of %d; archive is corrupted or cyclic", maxDirectoryDepth)
		}

		entry, ok := FindTile(entries, tileID)
		if !ok {
			// A valid archive with no entry for this tile: legitimate "no tile".
			return nil, false, nil
		}

		if entry.RunLength > 0 {
			data, err := f.readTile(entry)
			if err != nil {
				return nil, false, err
			}
			return data, true, nil
		}

		// RunLength == 0: the entry points at a leaf directory.
		leafLoc := dirLocation{
			offset: f.header.LeafDirectoryOffset + entry.Offset,
			length: uint64(entry.Length),
		}
		entries, err = f.loadLeaf(leafLoc)
		if err != nil {
			return nil, false, err
		}
	}
}

// loadLeaf returns a leaf directory, using the cache when possible.
func (f *TileFetcher) loadLeaf(loc dirLocation) ([]EntryV3, error) {
	if cached, ok := f.leaves[loc]; ok {
		return cached, nil
	}

	// Reject a leaf pointer that falls outside the declared leaf section.
	end, overflow := checkedAdd(loc.offset, loc.length)
	if overflow || loc.offset < f.header.LeafDirectoryOffset ||
		(f.header.LeafDirectoryLength > 0 && end > f.header.LeafDirectoryOffset+f.header.LeafDirectoryLength) {
		return nil, fmt.Errorf("leaf directory at offset=%d length=%d is outside the leaf section", loc.offset, loc.length)
	}

	b, err := readRangeStrict(f.ctx, f.bucket, f.key, int64(loc.offset), int64(loc.length))
	if err != nil {
		return nil, fmt.Errorf("failed to read leaf directory at offset=%d: %w", loc.offset, err)
	}
	f.countRead(int64(len(b)))

	entries, err := DeserializeEntriesChecked(b, f.header.InternalCompression)
	if err != nil {
		return nil, fmt.Errorf("corrupted leaf directory at offset=%d: %w", loc.offset, err)
	}
	if err := validateEntries(entries, f.header, false); err != nil {
		return nil, fmt.Errorf("invalid leaf directory at offset=%d: %w", loc.offset, err)
	}
	f.leaves[loc] = entries
	return entries, nil
}

// readTile fetches and verifies the tile bytes referenced by a tile entry.
func (f *TileFetcher) readTile(entry EntryV3) ([]byte, error) {
	tileStart := f.header.TileDataOffset + entry.Offset
	tileEnd, overflow := checkedAdd(tileStart, uint64(entry.Length))
	if overflow {
		return nil, fmt.Errorf("tile at offset=%d length=%d overflows the archive", entry.Offset, entry.Length)
	}
	// The tile must lie inside the declared tile data section.
	if tileStart < f.header.TileDataOffset ||
		(f.header.TileDataLength > 0 && tileEnd > f.header.TileDataOffset+f.header.TileDataLength) {
		return nil, fmt.Errorf("tile at offset=%d length=%d is outside the tile data section", entry.Offset, entry.Length)
	}
	if tileEnd > uint64(f.size) {
		return nil, fmt.Errorf("tile at offset=%d length=%d extends past the end of the archive", tileStart, entry.Length)
	}

	// A zero-length tile entry is a legitimate (empty) tile; there are no
	// bytes to fetch or checksum.
	if entry.Length == 0 {
		return []byte{}, nil
	}

	b, err := readRangeStrict(f.ctx, f.bucket, f.key, int64(tileStart), int64(entry.Length))
	if err != nil {
		return nil, fmt.Errorf("failed to read tile at offset=%d length=%d: %w", tileStart, entry.Length, err)
	}
	if err := verifyTileIntegrity(f.header, b); err != nil {
		return nil, fmt.Errorf("tile at offset=%d failed integrity check: %w", tileStart, err)
	}
	f.countRead(int64(len(b)))
	return b, nil
}

// validateEntries applies structural checks that do not depend on reading any
// further bytes. isRoot selects the slightly different rules for the root
// directory, whose zero-run-length entries reference leaf directories.
func validateEntries(entries []EntryV3, header HeaderV3, isRoot bool) error {
	if len(entries) == 0 {
		return nil
	}
	leafEnd := header.LeafDirectoryOffset + header.LeafDirectoryLength
	tileEnd := header.TileDataOffset + header.TileDataLength

	var lastID uint64
	for i, e := range entries {
		if i > 0 && e.TileID <= lastID {
			return fmt.Errorf("tile IDs are not strictly increasing at entry %d", i)
		}
		lastID = e.TileID

		end, overflow := checkedAdd(e.Offset, uint64(e.Length))
		if overflow {
			return fmt.Errorf("entry %d offset+length overflows uint64", i)
		}

		if e.RunLength == 0 {
			if !isRoot {
				// Leaf directories may only contain tile entries, not more pointers.
				return fmt.Errorf("leaf directory entry %d unexpectedly points at another directory", i)
			}
			if header.LeafDirectoryOffset+end > leafEnd && header.LeafDirectoryLength > 0 {
				return fmt.Errorf("entry %d references a leaf directory outside the leaf section", i)
			}
			continue
		}

		if header.TileDataOffset+end > tileEnd && header.TileDataLength > 0 {
			return fmt.Errorf("entry %d references tile data outside the tile section", i)
		}
	}
	return nil
}

// readAllAndClose drains a reader and always closes it.
func readAllAndClose(r io.ReadCloser) ([]byte, error) {
	defer r.Close()
	var buf bytes.Buffer
	if _, err := buf.ReadFrom(r); err != nil {
		return nil, err
	}
	return buf.Bytes(), nil
}
