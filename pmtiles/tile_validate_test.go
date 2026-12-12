package pmtiles

import (
	"context"
	"encoding/binary"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
)

func TestValidateHeader(t *testing.T) {
	base := HeaderV3{
		SpecVersion:         3,
		RootOffset:          127,
		RootLength:          10,
		MetadataOffset:      137,
		MetadataLength:      10,
		LeafDirectoryOffset: 147,
		LeafDirectoryLength: 10,
		TileDataOffset:      157,
		TileDataLength:      100,
		InternalCompression: Gzip,
		TileCompression:     Gzip,
	}

	// The last section ends exactly at the archive end (257 == 157+100).
	assert.Nil(t, ValidateHeader(base, 257))

	// A size that does not match the header's described layout is rejected,
	// catching both truncation and inserted bytes.
	assert.Error(t, ValidateHeader(base, 300))
	assert.Error(t, ValidateHeader(base, 200))

	// A section extending past the archive end is rejected.
	over := base
	over.TileDataLength = 1000
	assert.Error(t, ValidateHeader(over, 300))

	// An empty leaf section is valid regardless of its offset; the remaining
	// sections still have to reach the archive end.
	emptyLeaf := base
	emptyLeaf.LeafDirectoryLength = 0
	emptyLeaf.LeafDirectoryOffset = 0
	emptyLeaf.TileDataOffset = 147
	assert.Nil(t, ValidateHeader(emptyLeaf, 247))

	// Overflowing offset+length is rejected.
	overflow := base
	overflow.RootOffset = ^uint64(0) - 4
	overflow.RootLength = 10
	assert.Error(t, ValidateHeader(overflow, 300))

	// A too-small archive is rejected.
	assert.Error(t, ValidateHeader(base, 10))

	// Bad compression enum is rejected.
	badEnum := base
	badEnum.InternalCompression = 99
	assert.Error(t, ValidateHeader(badEnum, 257))
}

// buildDeepChainArchive makes an archive whose root entry points at a leaf
// directory that, when parsed, keeps yielding directory-pointer entries,
// proving GetTile terminates with an error instead of looping forever.
func TestDeepDirectoryChainTerminates(t *testing.T) {
	ctx := context.Background()

	// Build a directory whose single entry is a pointer (RunLength==0) to a
	// leaf at offset 0. Its Length must equal the directory's own serialized
	// size, which depends on the Length encoding; converge by fixed point.
	var dir []byte
	length := uint32(1)
	for {
		dir = SerializeEntries([]EntryV3{
			{TileID: 0, Offset: 0, Length: length, RunLength: 0},
		}, NoCompression)
		if uint32(len(dir)) == length {
			break
		}
		length = uint32(len(dir))
	}

	header := HeaderV3{
		SpecVersion:         3,
		RootOffset:          127,
		RootLength:          uint64(len(dir)),
		MetadataOffset:      127 + uint64(len(dir)),
		MetadataLength:      1,
		LeafDirectoryOffset: 127 + uint64(len(dir)) + 1,
		LeafDirectoryLength: uint64(len(dir)),
		TileDataOffset:      127 + uint64(len(dir))*2 + 1,
		TileDataLength:      1,
		InternalCompression: NoCompression,
		TileCompression:     NoCompression,
		TileType:            Mvt,
		MinZoom:             0,
		MaxZoom:             0,
	}
	hb := SerializeHeader(header)
	archive := append(append(append(hb, dir...), 0), dir...)
	archive = append(archive, 0)

	bucket := &mockBucket{items: map[string][]byte{"a.pmtiles": archive}}
	f, err := NewTileFetcher(ctx, bucket, "a.pmtiles")
	assert.Nil(t, err)

	done := make(chan struct{})
	go func() {
		defer close(done)
		_, found, ferr := f.GetTile(0, 0, 0)
		assert.Error(t, ferr)
		assert.False(t, found)
	}()
	select {
	case <-done:
	case <-time.After(2 * time.Second):
		t.Fatal("GetTile did not terminate on a cyclic directory chain")
	}
}

func TestDeserializeEntriesGarbageNoPanic(t *testing.T) {
	garbage := [][]byte{
		nil,
		{},
		{0},
		{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f},
		{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11},
		make([]byte, 500),
	}
	for _, g := range garbage {
		for _, comp := range []Compression{NoCompression, Gzip} {
			func() {
				defer func() {
					if r := recover(); r != nil {
						t.Fatalf("panic parsing garbage (comp=%d): %v", comp, r)
					}
				}()
				_, _ = DeserializeEntriesChecked(g, comp)
			}()
		}
	}

	// A truncated gzip directory must error rather than panic.
	full := SerializeEntries([]EntryV3{{TileID: 1, Offset: 0, Length: 5, RunLength: 1}}, Gzip)
	_, err := DeserializeEntriesChecked(full[:len(full)-2], Gzip)
	assert.Error(t, err)

	// A varint that runs past the buffer must error.
	truncatedVarint := []byte{0x80, 0x80, 0x80}
	_, err = DeserializeEntriesChecked(truncatedVarint, NoCompression)
	assert.Error(t, err)

	// Sanity for the bound varint in the helper.
	buf := make([]byte, binary.MaxVarintLen64)
	n := binary.PutUvarint(buf, 1_000_000_000)
	assert.Greater(t, n, 0)
}
