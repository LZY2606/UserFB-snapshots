package mvt

import (
	"bytes"
	"compress/gzip"
	"os"
	"path/filepath"
	"runtime"
	"testing"

	"github.com/paulmach/orb"
	"github.com/paulmach/orb/encoding/mvt/vectortile"
)

// --- minimal protobuf wire helpers, used to build deliberately malformed
// tiles that the normal encoder would refuse to produce. ---

func pbVarint(v uint64) []byte {
	var b []byte
	for v >= 0x80 {
		b = append(b, byte(v)|0x80)
		v >>= 7
	}
	return append(b, byte(v))
}

func pbTag(field int, wireType int) []byte {
	return pbVarint(uint64(field<<3 | wireType))
}

func pbBytesField(field int, payload []byte) []byte {
	out := pbTag(field, 2)
	out = append(out, pbVarint(uint64(len(payload)))...)
	return append(out, payload...)
}

func pbVarintField(field int, v uint64) []byte {
	return append(pbTag(field, 0), pbVarint(v)...)
}

func pbStringField(field int, s string) []byte {
	return pbBytesField(field, []byte(s))
}

// pbPackedVarints wraps already-encoded varint values into a length
// delimited, packed repeated field.
func pbPackedVarints(field int, words []uint32) []byte {
	var payload []byte
	for _, w := range words {
		payload = append(payload, pbVarint(uint64(w))...)
	}
	return pbBytesField(field, payload)
}

func tileWithLayers(layers ...[]byte) []byte {
	var out []byte
	for _, l := range layers {
		out = append(out, pbBytesField(3, l)...)
	}
	return out
}

// layer builds a well-formed layer body with the given version/extent and the
// provided raw feature messages.
func layer(name string, version, extent uint32, features ...[]byte) []byte {
	var out []byte
	out = append(out, pbStringField(1, name)...)
	for _, f := range features {
		out = append(out, pbBytesField(2, f)...)
	}
	out = append(out, pbVarintField(15, uint64(version))...)
	out = append(out, pbVarintField(5, uint64(extent))...)
	return out
}

func featureNoGeometry(id uint64, geomType vectortile.Tile_GeomType) []byte {
	var out []byte
	out = append(out, pbVarintField(1, id)...)
	out = append(out, pbVarintField(3, uint64(geomType))...)
	return out
}

func featureWithGeom(geomType vectortile.Tile_GeomType, words []uint32) []byte {
	var out []byte
	out = append(out, pbVarintField(3, uint64(geomType))...)
	out = append(out, pbPackedVarints(4, words)...)
	return out
}

// The samples shipped in tools/tilecheck/samples.
func sampleTile(t *testing.T, name string) []byte {
	t.Helper()
	data, err := os.ReadFile(filepath.Join("..", "..", "tools", "tilecheck", "samples", name))
	if err != nil {
		t.Fatalf("read sample %s: %v", name, err)
	}
	return data
}

func TestUnmarshal_MissingGeometry(t *testing.T) {
	// A feature without a geometry field must error regardless of its
	// position: first in a layer, later in a layer, or in a following layer.
	goodPoint := featureWithGeom(vectortile.Tile_POINT, []uint32{9, 10, 20}) // moveTo(1) (5,10)
	missing := featureNoGeometry(7, vectortile.Tile_LINESTRING)

	cases := map[string][]byte{
		"only feature":          tileWithLayers(layer("a", 2, 4096, missing)),
		"first feature":         tileWithLayers(layer("a", 2, 4096, missing, goodPoint)),
		"second feature":        tileWithLayers(layer("a", 2, 4096, goodPoint, missing)),
		"feature in next layer": tileWithLayers(layer("a", 2, 4096, goodPoint), layer("b", 2, 4096, missing)),
	}
	for name, data := range cases {
		t.Run(name, func(t *testing.T) {
			assertNoPanicAndError(t, data)
		})
	}
}

func TestUnmarshal_LayerValidation(t *testing.T) {
	goodPoint := featureWithGeom(vectortile.Tile_POINT, []uint32{9, 10, 20})

	t.Run("zero extent", func(t *testing.T) {
		assertNoPanicAndError(t, tileWithLayers(layer("a", 2, 0, goodPoint)))
	})
	t.Run("explicit zero version", func(t *testing.T) {
		var body []byte
		body = append(body, pbStringField(1, "a")...)
		body = append(body, pbBytesField(2, goodPoint)...)
		body = append(body, pbVarintField(15, 0)...)
		body = append(body, pbVarintField(5, 4096)...)
		assertNoPanicAndError(t, tileWithLayers(body))
	})
	t.Run("omitted version defaults to one", func(t *testing.T) {
		// No field 15: proto3 default semantics make this version 1, so it
		// must still decode.
		var body []byte
		body = append(body, pbStringField(1, "a")...)
		body = append(body, pbBytesField(2, goodPoint)...)
		body = append(body, pbVarintField(5, 4096)...)
		layers, err := Unmarshal(tileWithLayers(body))
		if err != nil {
			t.Fatalf("omitted version should use default 1: %v", err)
		}
		if layers[0].Version != 1 {
			t.Fatalf("expected default version 1, got %d", layers[0].Version)
		}
	})
	t.Run("missing name", func(t *testing.T) {
		var body []byte
		body = append(body, pbBytesField(2, goodPoint)...)
		body = append(body, pbVarintField(15, 2)...)
		body = append(body, pbVarintField(5, 4096)...)
		assertNoPanicAndError(t, tileWithLayers(body))
	})
}

func TestUnmarshal_BadGeometry(t *testing.T) {
	const (
		cmdMoveTo    = 1
		cmdLineTo    = 2
		cmdClosePath = 7
	)

	cases := map[string]struct {
		geomType vectortile.Tile_GeomType
		words    []uint32
	}{
		"empty geometry": {
			vectortile.Tile_POINT, nil,
		},
		"unknown geom type": {
			vectortile.Tile_GeomType(9), []uint32{9, 10, 20},
		},
		"invalid command zero": {
			vectortile.Tile_POINT, []uint32{0},
		},
		"invalid command three": {
			vectortile.Tile_LINESTRING, []uint32{(1 << 3) | 3},
		},
		"invalid command six": {
			vectortile.Tile_LINESTRING, []uint32{(1 << 3) | 6, 2, 2},
		},
		"move to with zero count": {
			vectortile.Tile_POINT, []uint32{cmdMoveTo},
		},
		"line to with zero count": {
			vectortile.Tile_LINESTRING, []uint32{9, 2, 2, cmdLineTo},
		},
		"close path count not one": {
			vectortile.Tile_POLYGON, []uint32{(2 << 3) | cmdClosePath},
		},
		"point with trailing command": {
			vectortile.Tile_POINT, []uint32{9, 10, 20, 9, 4, 6},
		},
		"declared count beyond data": {
			// moveTo with a huge count, nowhere near enough coordinates.
			vectortile.Tile_POINT, []uint32{(1 << 28) | cmdMoveTo, 2, 2},
		},
		"line missing line to": {
			// moveTo then closePath instead of lineTo.
			vectortile.Tile_LINESTRING, []uint32{9, 2, 2, (1 << 3) | cmdClosePath},
		},
		"polygon ring not closed": {
			// moveTo + lineTo, but no terminating closePath.
			vectortile.Tile_POLYGON, []uint32{9, 2, 2, 18, 4, 4, 0, 0},
		},
		"polygon close path with no ring": {
			vectortile.Tile_POLYGON, []uint32{(1 << 3) | cmdClosePath},
		},
	}
	for name, tc := range cases {
		t.Run(name, func(t *testing.T) {
			data := tileWithLayers(layer("a", 2, 4096, featureWithGeom(tc.geomType, tc.words)))
			assertNoPanicAndError(t, data)
		})
	}
}

func TestUnmarshal_BadSampleTiles(t *testing.T) {
	bad := []string{
		"poi_huge_count.mvt",
		"ring_without_close.mvt",
		"first_feature_no_geometry.mvt",
		"second_feature_no_geometry.mvt",
		"zero_extent.mvt",
	}
	for _, name := range bad {
		t.Run(name, func(t *testing.T) {
			assertNoPanicAndError(t, sampleTile(t, name))
		})
	}
}

func TestUnmarshal_GzipTruncation(t *testing.T) {
	valid := sampleTile(t, "ok_roads.mvt")
	var buf bytes.Buffer
	w := gzip.NewWriter(&buf)
	if _, err := w.Write(valid); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	gz := buf.Bytes()

	for name, data := range map[string][]byte{
		"one byte":     gz[:1],
		"half stream":  gz[:len(gz)/2],
		"missing tail": gz[:len(gz)-1],
	} {
		t.Run(name, func(t *testing.T) {
			func() {
				defer func() {
					if r := recover(); r != nil {
						t.Fatalf("panic: %v", r)
					}
				}()
				if _, err := UnmarshalGzipped(data); err == nil {
					t.Fatal("expected error for truncated gzip, got nil")
				}
			}()
		})
	}
}

func TestUnmarshal_GzipBombIsCapped(t *testing.T) {
	// Highly compressible payload whose decompressed size dwarfs the input.
	payload := bytes.Repeat([]byte{0x1a, 0xff, 0xff, 0xff, 0xff, 0x0f}, 5_000_000)
	var buf bytes.Buffer
	w := gzip.NewWriter(&buf)
	if _, err := w.Write(payload); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}

	gz := buf.Bytes()
	assertNoPanicAndError(t, gz)

	allocated := minDecodeAlloc(t, func() {
		_, _ = UnmarshalGzipped(gz)
	})
	if budget := uint64(12*len(gz) + 4096); allocated > budget {
		t.Fatalf("gzip bomb allocated %d bytes, budget %d", allocated, budget)
	}
}

// TestUnmarshal_GzipTruncationBudget makes sure even a tiny, truncated gzip
// stream stays inside the per-tile memory budget.
func TestUnmarshal_GzipTruncationBudget(t *testing.T) {
	valid := sampleTile(t, "ok_roads.mvt")
	var buf bytes.Buffer
	w := gzip.NewWriter(&buf)
	if _, err := w.Write(valid); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	gz := buf.Bytes()

	for _, data := range [][]byte{gz[:1], gz[:len(gz)/2], gz[:len(gz)-1]} {
		allocated := minDecodeAlloc(t, func() {
			_, _ = UnmarshalGzipped(data)
		})
		if budget := uint64(12*len(data) + 4096); allocated > budget {
			t.Fatalf("truncated gzip (%d B) allocated %d bytes, budget %d",
				len(data), allocated, budget)
		}
	}
}

// TestUnmarshal_GarbageNeverPanics feeds a deterministic spread of malformed
// byte sequences through both entry points and requires errors, never panics.
func TestUnmarshal_GarbageNeverPanics(t *testing.T) {
	garbage := [][]byte{
		nil,
		{},
		{0x00},
		{0xff},
		{0x1f},
		{0x1f, 0x8b},
		{0x1a, 0xff, 0xff, 0xff, 0xff, 0x0f},
		{0x08, 0xff, 0xff, 0xff, 0xff, 0x0f},
		{0x1a, 0x01, 0x00},
		bytes.Repeat([]byte{0xff}, 64),
		bytes.Repeat([]byte{0x1a, 0x02, 0x08, 0x01}, 16),
	}
	for i, data := range garbage {
		func() {
			defer func() {
				if r := recover(); r != nil {
					t.Fatalf("case %d: Unmarshal panicked: %v", i, r)
				}
			}()
			// Garbage may or may not be gzip-detected, but must not panic and
			// a successful decode must only contain valid data.
			if layers, err := Unmarshal(data); err == nil {
				for _, l := range layers {
					if l.Extent == 0 || l.Version == 0 || l.Name == "" {
						t.Fatalf("case %d: invalid layer accepted: %+v", i, l)
					}
					for _, f := range l.Features {
						if f.Geometry == nil {
							t.Fatalf("case %d: feature with nil geometry accepted", i)
						}
					}
				}
			}
		}()
	}
}

// TestUnmarshalGzipped_Concurrent exercises the shared gzip reader pool under
// parallel load so the race detector can catch any data race.
func TestUnmarshalGzipped_Concurrent(t *testing.T) {
	valid := sampleTile(t, "ok_roads.mvt")
	var buf bytes.Buffer
	w := gzip.NewWriter(&buf)
	if _, err := w.Write(valid); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	gz := buf.Bytes()

	const goroutines = 32
	const iterations = 20
	done := make(chan error, goroutines)
	for i := 0; i < goroutines; i++ {
		go func() {
			for j := 0; j < iterations; j++ {
				if _, err := UnmarshalGzipped(gz); err != nil {
					done <- err
					return
				}
			}
			done <- nil
		}()
	}
	for i := 0; i < goroutines; i++ {
		if err := <-done; err != nil {
			t.Fatalf("concurrent decode failed: %v", err)
		}
	}
}

// TestUnmarshal_BadTileMemoryBudget enforces the hard requirement that
// decoding a bad tile never allocates more than 12x its size plus 4 KiB.
func TestUnmarshal_BadTileMemoryBudget(t *testing.T) {
	bad := []string{
		"poi_huge_count.mvt",
		"ring_without_close.mvt",
		"first_feature_no_geometry.mvt",
		"second_feature_no_geometry.mvt",
		"zero_extent.mvt",
	}
	for _, name := range bad {
		t.Run(name, func(t *testing.T) {
			data := sampleTile(t, name)
			allocated := minDecodeAlloc(t, func() {
				_, _ = Unmarshal(data)
			})
			budget := uint64(12*len(data) + 4096)
			if allocated > budget {
				t.Fatalf("%s: allocated %d bytes, budget %d", name, allocated, budget)
			}
		})
	}
}

// TestUnmarshal_RepeatedTags tolerates out-of-spec but parseable attribute
// references exactly as before, while keeping memory proportional to the
// key count rather than the (repeated) tag count.
func TestUnmarshal_RepeatedTags(t *testing.T) {
	data := sampleTile(t, "repeated_tags.mvt")
	layers, err := Unmarshal(data)
	if err != nil {
		t.Fatalf("tolerated tile must still decode: %v", err)
	}
	if len(layers) != 1 || len(layers[0].Features) != 1 {
		t.Fatalf("unexpected shape: %+v", layers)
	}
	got, ok := layers[0].Features[0].Geometry.(orb.Point)
	if !ok {
		t.Fatalf("expected point, got %T", layers[0].Features[0].Geometry)
	}
	if got != (orb.Point{25, 17}) {
		t.Fatalf("unexpected point: %v", got)
	}

	allocated := minDecodeAlloc(t, func() {
		_, _ = Unmarshal(data)
	})
	budget := uint64(12*len(data) + 4096)
	if allocated > budget {
		t.Fatalf("repeated tags allocated %d bytes, budget %d", allocated, budget)
	}
}

func TestUnmarshal_LegalSampleStillDecodes(t *testing.T) {
	layers, err := Unmarshal(sampleTile(t, "ok_roads.mvt"))
	if err != nil {
		t.Fatalf("legal tile must decode: %v", err)
	}
	if len(layers) != 2 {
		t.Fatalf("expected 2 layers, got %d", len(layers))
	}
	features := 0
	for _, l := range layers {
		if l.Extent != 4096 || l.Version == 0 {
			t.Fatalf("unexpected layer header: %+v", l)
		}
		for _, f := range l.Features {
			if f.Geometry == nil {
				t.Fatal("legal feature must keep its geometry")
			}
			features++
		}
	}
	if features != 80 {
		t.Fatalf("expected 80 features, got %d", features)
	}
}

func assertNoPanicAndError(t *testing.T, data []byte) {
	t.Helper()
	func() {
		defer func() {
			if r := recover(); r != nil {
				t.Fatalf("decoder panicked on malformed tile: %v", r)
			}
		}()
		if _, err := Unmarshal(data); err == nil {
			t.Fatal("expected an error for malformed tile, got nil")
		}
	}()
}

// minDecodeAlloc reports the smallest TotalAlloc delta across several runs,
// which filters out incidental allocations and reflects the steady-state cost
// of the decode itself.
func minDecodeAlloc(t *testing.T, fn func()) uint64 {
	t.Helper()
	var min uint64 = 1<<63 - 1
	for i := 0; i < 5; i++ {
		runtime.GC()
		var before, after runtime.MemStats
		runtime.ReadMemStats(&before)
		fn()
		runtime.ReadMemStats(&after)
		if d := after.TotalAlloc - before.TotalAlloc; d < min {
			min = d
		}
	}
	return min
}
