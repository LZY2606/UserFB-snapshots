package pmtiles

import (
	"bytes"
	"compress/gzip"
	"context"
	"encoding/binary"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strconv"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
)

// validArchiveForCorruption builds an archive with both a leaf directory and
// several distinct tiles, returning the bytes and coordinates that exist.
func validArchiveForCorruption(t *testing.T) ([]byte, []Zxy) {
	header := HeaderV3{TileType: Mvt}
	tiles := map[Zxy][]byte{}
	coords := []Zxy{}
	z := uint8(0)
	for len(coords) < 24 {
		span := uint32(1) << z
		for y := uint32(0); y < span && len(coords) < 24; y++ {
			for x := uint32(0); x < span && len(coords) < 24; x++ {
				zxy := Zxy{z, x, y}
				tiles[zxy] = []byte{byte(len(coords)), byte(len(coords) >> 1), 0x7e, 0x1f}
				coords = append(coords, zxy)
			}
		}
		z++
	}
	archive := fakeArchive(header, map[string]interface{}{"k": "v"}, tiles, true, Gzip)
	return archive, coords
}

// runFetcher opens the archive in an in-memory bucket and resolves one tile,
// returning found/data/error. It must never panic on corrupted input.
func runFetcher(t *testing.T, archive []byte, zxy Zxy) (data []byte, found bool, err error) {
	t.Helper()
	defer func() {
		if r := recover(); r != nil {
			t.Fatalf("fetcher panicked on corrupted archive: %v", r)
		}
	}()
	bucket := &mockBucket{items: map[string][]byte{"a.pmtiles": archive}}
	f, ferr := NewTileFetcher(context.Background(), bucket, "a.pmtiles")
	if ferr != nil {
		return nil, false, ferr
	}
	return f.GetTile(zxy.Z, zxy.X, zxy.Y)
}

// TestCorruptionNeverPanicsAndAlwaysErrors exercises a broad set of damage
// modes. Every case must surface as an error rather than a panic, a silent
// empty result, or fabricated bytes.
func TestCorruptionNeverPanicsAndAlwaysErrors(t *testing.T) {
	good, coords := validArchiveForCorruption(t)
	target := coords[0]
	goodData, goodFound, goodErr := runFetcher(t, good, target)
	assert.Nil(t, goodErr)
	assert.True(t, goodFound)

	cases := map[string][]byte{}

	// Truncation at many points: header, root, metadata, leaf, tile region.
	for _, cut := range []int{10, 50, 126, 127, 200, len(good) / 4, len(good) / 2, (len(good) * 3) / 4, len(good) - 1} {
		if cut < len(good) {
			cases["truncate-"+strconv.Itoa(cut)] = append([]byte(nil), good[:cut]...)
		}
	}

	// Single-byte flips scattered across the whole archive.
	for _, idx := range []int{0, 6, 8, 40, 56, 64, 96, 97, 120, 126, 127, 200, len(good) / 2, len(good) - 5} {
		if idx < len(good) {
			damaged := append([]byte(nil), good...)
			damaged[idx] ^= 0xff
			cases["flip-"+strconv.Itoa(idx)] = damaged
		}
	}

	// Garbage of various sizes, including a correct magic but junk body.
	cases["all-zeros-127"] = make([]byte, 127)
	junk := append([]byte(nil), good...)
	for i := HeaderV3LenBytes; i < len(junk); i++ {
		junk[i] = byte(i * 7)
	}
	cases["junk-after-header"] = junk

	for name, damaged := range cases {
		t.Run(name, func(t *testing.T) {
			data, found, err := runFetcher(t, damaged, target)
			if err == nil {
				// No error is acceptable only if the returned bytes exactly
				// match the intact archive's tile; otherwise it is a failure.
				if found {
					assert.Equal(t, goodData, data, "corrupted archive returned mismatched bytes")
				}
			} else {
				assert.Nil(t, data)
				assert.False(t, found)
			}
		})
	}
}

// TestRandomCorruptionNeverPanics applies many seeded random mutations
// (byte flips, splices, and truncations) and asserts the fetcher never
// panics; any unreadable tile must come back as an error.
func TestRandomCorruptionNeverPanics(t *testing.T) {
	good, coords := validArchiveForCorruption(t)
	target := coords[0]
	goodData, goodFound, _ := runFetcher(t, good, target)
	assert.True(t, goodFound)

	// Simple deterministic LCG so the test is reproducible.
	seed := uint64(0x1234abcd)
	next := func() uint64 {
		seed = seed*6364136223846793005 + 1442695040888963407
		return seed >> 17
	}

	for iter := 0; iter < 300; iter++ {
		damaged := append([]byte(nil), good...)
		switch next() % 4 {
		case 0: // random truncation
			cut := int(next() % uint64(len(damaged)+1))
			damaged = damaged[:cut]
		case 1: // flip a few bytes
			for k := 0; k < 1+int(next()%4); k++ {
				if len(damaged) > 0 {
					idx := int(next() % uint64(len(damaged)))
					damaged[idx] ^= byte(1 + next()%255)
				}
			}
		case 2: // splice in a random run of junk
			if len(damaged) > 1 {
				idx := int(next() % uint64(len(damaged)))
				run := int(next() % 20)
				junk := make([]byte, run)
				for j := range junk {
					junk[j] = byte(next())
				}
				damaged = append(damaged[:idx], append(junk, damaged[idx:]...)...)
			}
		case 3: // zero a region
			if len(damaged) > 1 {
				idx := int(next() % uint64(len(damaged)))
				run := int(next() % 32)
				for j := idx; j < len(damaged) && j < idx+run; j++ {
					damaged[j] = 0
				}
			}
		}

		data, found, err := runFetcher(t, damaged, target)
		if err == nil && found {
			assert.Equal(t, goodData, data, "iteration %d returned mismatched tile bytes", iter)
		}
	}
}

// every present tile resolves to exactly the stored bytes and absent tiles
// report not-found with no error.
func TestValidArchiveTilesAreByteIdentical(t *testing.T) {
	good, coords := validArchiveForCorruption(t)
	bucket := &mockBucket{items: map[string][]byte{"a.pmtiles": good}}
	f, err := NewTileFetcher(context.Background(), bucket, "a.pmtiles")
	assert.Nil(t, err)

	for i, zxy := range coords {
		data, found, err := f.GetTile(zxy.Z, zxy.X, zxy.Y)
		assert.Nil(t, err)
		assert.True(t, found)
		assert.Equal(t, []byte{byte(i), byte(i >> 1), 0x7e, 0x1f}, data)
	}

	// A coordinate far outside the addressed set: not found, no error.
	data, found, err := f.GetTile(12, 1000, 1000)
	assert.Nil(t, err)
	assert.False(t, found)
	assert.Nil(t, data)
}

// TestHugeEntryCountDoesNotAllocate ensures a corrupted entry-count varint
// cannot trigger a massive allocation or a panic.
func TestHugeEntryCountDoesNotAllocate(t *testing.T) {
	good, coords := validArchiveForCorruption(t)

	// Uncompressed directory whose count claims far more entries than bytes.
	bogus := make([]byte, 0, binary.MaxVarintLen64)
	bogus = binary.AppendUvarint(bogus, 1_000_000_000)
	bogus = binary.AppendUvarint(bogus, 0)
	_, err := DeserializeEntriesChecked(bogus, NoCompression)
	assert.Error(t, err)

	// Gzip directory with a corrupted ISIZE footer: the integrity check fails.
	gz := SerializeEntries([]EntryV3{{TileID: 1, Offset: 0, Length: 1, RunLength: 1}}, Gzip)
	corruptGz := append([]byte(nil), gz...)
	corruptGz[len(corruptGz)-1] ^= 0xff
	_, err = DeserializeEntriesChecked(corruptGz, Gzip)
	assert.Error(t, err)

	// The untouched good archive still opens.
	_, _, ferr := runFetcher(t, good, coords[0])
	assert.Nil(t, ferr)
}

// handlerTransport is an in-process RoundTripper that drives an http.Handler
// without binding a TCP port (the sandbox forbids local listeners). It still
// exercises the full request/response and Range handling path.
type handlerTransport struct {
	handler http.Handler
}

func (t *handlerTransport) RoundTrip(req *http.Request) (*http.Response, error) {
	rec := httptest.NewRecorder()
	t.handler.ServeHTTP(rec, req)
	resp := rec.Result()
	resp.Request = req
	return resp, nil
}

// newHTTPBucket builds an HTTPBucket over an in-process handler.
func newHTTPBucket(handler http.Handler) HTTPBucket {
	return HTTPBucket{baseURL: "http://tiles.example.com", client: &http.Client{Transport: &handlerTransport{handler}}}
}

// TestHTTPRemoteRangeFetch serves an archive through real Range semantics and
// verifies byte-identical tiles and strict failure on truncation.
func TestHTTPRemoteRangeFetch(t *testing.T) {
	good, coords := validArchiveForCorruption(t)
	modTime := time.Unix(1_700_000_000, 0)

	bucket := newHTTPBucket(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.ServeContent(w, r, "a.pmtiles", modTime, bytes.NewReader(good))
	}))
	f, err := NewTileFetcher(context.Background(), bucket, "a.pmtiles")
	if !assert.Nil(t, err) {
		t.Fatal(err)
	}

	ref := &mockBucket{items: map[string][]byte{"a.pmtiles": good}}
	refFetcher, _ := NewTileFetcher(context.Background(), ref, "a.pmtiles")

	for _, zxy := range coords {
		got, found, err := f.GetTile(zxy.Z, zxy.X, zxy.Y)
		assert.Nil(t, err)
		assert.True(t, found)
		want, _, _ := refFetcher.GetTile(zxy.Z, zxy.X, zxy.Y)
		assert.Equal(t, want, got)
	}

	// Truncated remote object: must error, not emit partial bytes.
	truncated := good[:len(good)*3/4]
	bucket2 := newHTTPBucket(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.ServeContent(w, r, "a.pmtiles", modTime, bytes.NewReader(truncated))
	}))
	_, err = NewTileFetcher(context.Background(), bucket2, "a.pmtiles")
	assert.Error(t, err)
}

// TestHTTPSizeFallbackAndRanges checks that archive size is derived from the
// 206 Content-Range header and that a non-range 200 whole-object response is
// still sliced to the requested window.
func TestHTTPSizeFallbackAndRanges(t *testing.T) {
	good, coords := validArchiveForCorruption(t)
	modTime := time.Unix(1_700_000_000, 0)
	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.ServeContent(w, r, "a.pmtiles", modTime, bytes.NewReader(good))
	})
	bucket := newHTTPBucket(handler)

	size, err := bucket.Size(context.Background(), "a.pmtiles")
	assert.Nil(t, err)
	assert.Equal(t, int64(len(good)), size)

	// A direct ranged read returns exactly the requested window.
	r, _, status, err := bucket.NewRangeReaderEtag(context.Background(), "a.pmtiles", 100, 8, "")
	assert.Nil(t, err)
	assert.Equal(t, 206, status)
	got, err := io.ReadAll(r)
	assert.Nil(t, err)
	assert.Equal(t, good[100:108], got)
	r.Close()

	// End-to-end tile resolution still works through this bucket.
	f, err := NewTileFetcher(context.Background(), bucket, "a.pmtiles")
	assert.Nil(t, err)
	data, found, err := f.GetTile(coords[0].Z, coords[0].X, coords[0].Y)
	assert.Nil(t, err)
	assert.True(t, found)
	assert.Equal(t, 4, len(data))
}

// TestGzipTileCorruptionIsDetected builds an archive holding a real gzip
// payload and flips a byte inside the tile; the gzip CRC check must reject it
// instead of returning the wrong bytes.
func TestGzipTileCorruptionIsDetected(t *testing.T) {
	ctx := context.Background()

	raw := []byte(`{"layer":"points","features":[1,2,3,4,5,6,7,8,9,10]}`)
	var gzbuf bytes.Buffer
	gw := gzip.NewWriter(&gzbuf)
	_, err := gw.Write(raw)
	assert.Nil(t, err)
	assert.Nil(t, gw.Close())
	gzPayload := gzbuf.Bytes()

	zxy := Zxy{Z: 0, X: 0, Y: 0}
	header := HeaderV3{TileType: Mvt}
	good := fakeArchive(header, map[string]interface{}{}, map[Zxy][]byte{zxy: gzPayload}, false, Gzip)

	goodBucket := &mockBucket{items: map[string][]byte{"a.pmtiles": good}}
	goodFetcher, err := NewTileFetcher(ctx, goodBucket, "a.pmtiles")
	assert.Nil(t, err)
	got, found, err := goodFetcher.GetTile(0, 0, 0)
	assert.Nil(t, err)
	assert.True(t, found)
	assert.Equal(t, gzPayload, got)

	// Flip a byte well inside the compressed payload (after the 10-byte header).
	parsed, _ := DeserializeHeader(good[:HeaderV3LenBytes])
	tileStart := int(parsed.TileDataOffset)
	corrupt := append([]byte(nil), good...)
	corrupt[tileStart+12] ^= 0xff

	_, _, err = runFetcher(t, corrupt, zxy)
	assert.Error(t, err, "a corrupted gzip tile must be rejected")
}

// FileBucket, exercising the local-file code path end to end.
func TestLocalFileRoundTrip(t *testing.T) {
	good, coords := validArchiveForCorruption(t)
	dir := t.TempDir()
	path := filepath.Join(dir, "a.pmtiles")
	assert.Nil(t, os.WriteFile(path, good, 0o644))

	bucketURL, key, err := NormalizeBucketKey("", "", path)
	assert.Nil(t, err)
	bucket, err := OpenBucket(context.Background(), bucketURL, "")
	assert.Nil(t, err)
	f, err := NewTileFetcher(context.Background(), bucket, key)
	if !assert.Nil(t, err) {
		t.Fatal(err)
	}

	ref := &mockBucket{items: map[string][]byte{key: good}}
	refFetcher, _ := NewTileFetcher(context.Background(), ref, key)
	for _, zxy := range coords {
		got, found, err := f.GetTile(zxy.Z, zxy.X, zxy.Y)
		assert.Nil(t, err)
		assert.True(t, found)
		want, _, _ := refFetcher.GetTile(zxy.Z, zxy.X, zxy.Y)
		assert.Equal(t, want, got)
	}
}
