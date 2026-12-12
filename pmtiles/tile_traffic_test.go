package pmtiles

import (
	"bytes"
	"context"
	"io"
	"testing"

	"github.com/stretchr/testify/assert"
)

// oldStyleFetch mirrors the pre-fix show.go tile algorithm: it re-reads the
// root directory on every call even though the initial 16 KiB read already
// contains it, and performs no caching between calls. It exists only to
// quantify the origin-traffic improvement.
func oldStyleFetch(ctx context.Context, b Bucket, key string, header HeaderV3, tileID uint64) ([]byte, bool) {
	dirOffset := header.RootOffset
	dirLength := header.RootLength

	for depth := 0; depth <= 3; depth++ {
		r, err := b.NewRangeReader(ctx, key, int64(dirOffset), int64(dirLength))
		if err != nil {
			return nil, false
		}
		data, _ := io.ReadAll(r)
		r.Close()
		directory := DeserializeEntries(bytes.NewBuffer(data), header.InternalCompression)
		entry, ok := FindTile(directory, tileID)
		if !ok {
			return nil, false
		}
		if entry.RunLength > 0 {
			tr, err := b.NewRangeReader(ctx, key, int64(header.TileDataOffset+entry.Offset), int64(entry.Length))
			if err != nil {
				return nil, false
			}
			tile, _ := io.ReadAll(tr)
			tr.Close()
			return tile, true
		}
		dirOffset = header.LeafDirectoryOffset + entry.Offset
		dirLength = uint64(entry.Length)
	}
	return nil, false
}

func buildTrafficArchive(t *testing.T, leaves bool, tileCount int) ([]byte, HeaderV3, []Zxy) {
	header := HeaderV3{TileType: Mvt}
	tiles := map[Zxy][]byte{}
	coords := []Zxy{}

	// Enumerate unique coordinates across increasing zoom levels until we
	// hold tileCount distinct tiles, so request counts are deterministic.
	z := uint8(0)
	for len(coords) < tileCount {
		span := uint32(1) << z
		for y := uint32(0); y < span && len(coords) < tileCount; y++ {
			for x := uint32(0); x < span && len(coords) < tileCount; x++ {
				zxy := Zxy{z, x, y}
				payload := bytes.Repeat([]byte{byte(len(coords)), byte(len(coords) >> 1), 7}, 50)
				tiles[zxy] = payload
				coords = append(coords, zxy)
			}
		}
		z++
	}
	archive := fakeArchive(header, map[string]interface{}{}, tiles, leaves, Gzip)
	parsed, err := DeserializeHeader(archive[:HeaderV3LenBytes])
	assert.Nil(t, err)
	return archive, parsed, coords
}

func TestTrafficReductionSharedFetcher(t *testing.T) {
	for _, leaves := range []bool{false, true} {
		name := "flat"
		if leaves {
			name = "leaves"
		}
		t.Run(name, func(t *testing.T) {
			ctx := context.Background()
			archive, header, coords := buildTrafficArchive(t, leaves, 40)
			key := "archive.pmtiles"

			// Baseline: old algorithm, one cold call per tile, plus the initial
			// header read each call performed.
			oldBucket := &mockBucket{items: map[string][]byte{key: archive}}
			oldBytes := map[Zxy][]byte{}
			for _, zxy := range coords {
				hr, _ := oldBucket.NewRangeReader(ctx, key, 0, 16384)
				io.ReadAll(hr)
				hr.Close()
				id := ZxyToID(zxy.Z, zxy.X, zxy.Y)
				data, found := oldStyleFetch(ctx, oldBucket, key, header, id)
				if found {
					oldBytes[zxy] = data
				}
			}

			// New: a single fetcher serves the whole workload, caching directories.
			newBucket := &mockBucket{items: map[string][]byte{key: archive}}
			fetcher, err := NewTileFetcher(ctx, newBucket, key)
			assert.Nil(t, err)
			for _, zxy := range coords {
				data, found, err := fetcher.GetTile(zxy.Z, zxy.X, zxy.Y)
				assert.Nil(t, err)
				if found {
					assert.Equal(t, oldBytes[zxy], data, "tile %v bytes must match", zxy)
				}
			}

			t.Logf("old requests=%d bytes=%d ; new requests=%d bytes=%d ; ratio=%.3f",
				oldBucket.Requests, oldBucket.BytesRead,
				newBucket.Requests, newBucket.BytesRead,
				float64(newBucket.Requests)/float64(oldBucket.Requests))

			assert.LessOrEqual(t, float64(newBucket.Requests), 0.62*float64(oldBucket.Requests),
				"range requests must drop to at most 62%%")
			assert.LessOrEqual(t, float64(newBucket.BytesRead), 1.3*float64(oldBucket.BytesRead),
				"bytes read must stay within 1.3x")
		})
	}
}

func TestTrafficReductionColdPerTile(t *testing.T) {
	ctx := context.Background()
	archive, header, coords := buildTrafficArchive(t, true, 40)
	key := "archive.pmtiles"

	oldBucket := &mockBucket{items: map[string][]byte{key: archive}}
	newBucket := &mockBucket{items: map[string][]byte{key: archive}}

	var oldReqs, newReqs int64
	for _, zxy := range coords {
		before := oldBucket.Requests
		hr, _ := oldBucket.NewRangeReader(ctx, key, 0, 16384)
		io.ReadAll(hr)
		hr.Close()
		id := ZxyToID(zxy.Z, zxy.X, zxy.Y)
		oldStyleFetch(ctx, oldBucket, key, header, id)
		oldReqs += int64(oldBucket.Requests - before)

		before2 := newBucket.Requests
		f, err := NewTileFetcher(ctx, newBucket, key)
		assert.Nil(t, err)
		_, _, err = f.GetTile(zxy.Z, zxy.X, zxy.Y)
		assert.Nil(t, err)
		newReqs += int64(newBucket.Requests - before2)
	}

	t.Logf("cold per-tile: old=%d new=%d ratio=%.3f", oldReqs, newReqs, float64(newReqs)/float64(oldReqs))
	// Even fully cold, the redundant root re-read is gone.
	assert.Less(t, newReqs, oldReqs)
}
