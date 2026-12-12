package osmpbf

import (
	"bytes"
	"compress/zlib"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/qedus/osmpbf/OSMPBF"
	"google.golang.org/protobuf/proto"
)

// This file is the regression suite for the hardening work: the four incident
// classes reproduced by testdata/sample-*.pbf plus generated legal and
// malformed PBF files. Everything here is offline and deterministic.

const rbAllocLimitBytes = 12 << 20

// ---------------------------------------------------------------------------
// Minimal PBF writer helpers for generating in-memory test files.
// ---------------------------------------------------------------------------

type rbBuilder struct {
	buf bytes.Buffer
}

func (b *rbBuilder) appendBlock(blockType string, blob *OSMPBF.Blob) {
	blobBytes, err := proto.Marshal(blob)
	if err != nil {
		panic(err)
	}
	header := &OSMPBF.BlobHeader{
		Type:     proto.String(blockType),
		Datasize: proto.Int32(int32(len(blobBytes))),
	}
	headerBytes, err := proto.Marshal(header)
	if err != nil {
		panic(err)
	}
	var prefix [4]byte
	binary.BigEndian.PutUint32(prefix[:], uint32(len(headerBytes)))
	b.buf.Write(prefix[:])
	b.buf.Write(headerBytes)
	b.buf.Write(blobBytes)
}

func (b *rbBuilder) bytes() []byte { return b.buf.Bytes() }

func rbZlibBlob(raw []byte, rawSizeOverride *int32) *OSMPBF.Blob {
	var zbuf bytes.Buffer
	w := zlib.NewWriter(&zbuf)
	if _, err := w.Write(raw); err != nil {
		panic(err)
	}
	if err := w.Close(); err != nil {
		panic(err)
	}
	rawSize := int32(len(raw))
	if rawSizeOverride != nil {
		rawSize = *rawSizeOverride
	}
	return &OSMPBF.Blob{
		RawSize: &rawSize,
		Data:    &OSMPBF.Blob_ZlibData{ZlibData: zbuf.Bytes()},
	}
}

func rbRawBlob(raw []byte) *OSMPBF.Blob {
	rawSize := int32(len(raw))
	return &OSMPBF.Blob{
		RawSize: &rawSize,
		Data:    &OSMPBF.Blob_Raw{Raw: raw},
	}
}

func rbHeaderBlock(features ...string) []byte {
	hb := &OSMPBF.HeaderBlock{RequiredFeatures: features}
	b, err := proto.Marshal(hb)
	if err != nil {
		panic(err)
	}
	return b
}

func rbFileWithHeader(dataBlocks ...*OSMPBF.Blob) []byte {
	var b rbBuilder
	b.appendBlock("OSMHeader", rbZlibBlob(rbHeaderBlock("OsmSchema-V0.6", "DenseNodes"), nil))
	for _, blob := range dataBlocks {
		b.appendBlock("OSMData", blob)
	}
	return b.bytes()
}

// ---------------------------------------------------------------------------
// Drain / shutdown helpers.
// ---------------------------------------------------------------------------

func rbDrain(t *testing.T, r io.Reader, workers int, smallBuffer bool) (*Decoder, []interface{}, error) {
	t.Helper()
	d := NewDecoder(r)
	if smallBuffer {
		d.SetBufferSize(1) // exercises the growing buffers, as the upstream tests do
	}
	if err := d.Start(workers); err != nil {
		return d, nil, err
	}
	var objects []interface{}
	var lastErr error
	for {
		v, err := d.Decode()
		if err != nil {
			lastErr = err
			break
		}
		objects = append(objects, v)
	}
	return d, objects, lastErr
}

func rbCounts(objects []interface{}) (nc, wc, rc int) {
	for _, v := range objects {
		switch v.(type) {
		case *Node:
			nc++
		case *Way:
			wc++
		case *Relation:
			rc++
		}
	}
	return
}

// rbAssertPipelineStopped waits for every decoder-spawned goroutine via the
// internal WaitGroup and then checks runtime.NumGoroutine returns to the
// pre-decoder baseline, mirroring what the production service observes.
func rbAssertPipelineStopped(t *testing.T, d *Decoder, baseline int) {
	t.Helper()

	wgDone := make(chan struct{})
	go func() {
		d.wg.Wait()
		close(wgDone)
	}()
	select {
	case <-wgDone:
	case <-time.After(5 * time.Second):
		t.Fatalf("decoder goroutines did not exit within 5s (NumGoroutine=%d)", runtime.NumGoroutine())
	}

	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if runtime.NumGoroutine() <= baseline {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Errorf("NumGoroutine=%d did not return to baseline %d within 5s", runtime.NumGoroutine(), baseline)
}

func rbMustReadFixture(t *testing.T, name string) []byte {
	t.Helper()
	data, err := os.ReadFile(filepath.Join("testdata", name))
	if err != nil {
		t.Fatal(err)
	}
	return data
}

// ---------------------------------------------------------------------------
// 1-2: the four provided incident fixtures.
// ---------------------------------------------------------------------------

func TestRobustProvidedFixtures(t *testing.T) {
	cases := []struct {
		file      string
		nodes     int
		ways      int
		relations int
		wantEOF   bool
		wantUEOF  bool
		wantErr   bool
	}{
		{file: "sample.pbf", nodes: 2000, ways: 200, relations: 20, wantEOF: true},
		{file: "sample-cut.pbf", nodes: 2000, wantUEOF: true, wantErr: true},
		{file: "sample-rawsize.pbf", wantErr: true},
		{file: "sample-dense-bad.pbf", wantErr: true},
	}

	for _, tc := range cases {
		for _, workers := range []int{1, 4, 8} {
			tc := tc
			workers := workers
			t.Run(fmt.Sprintf("%s/j%d", tc.file, workers), func(t *testing.T) {
				data := rbMustReadFixture(t, tc.file)
				baseline := runtime.NumGoroutine()

				d, objects, err := rbDrain(t, bytes.NewReader(data), workers, false)
				nc, wc, rc := rbCounts(objects)
				t.Logf("%s j=%d: nodes=%d ways=%d rels=%d err=%v", tc.file, workers, nc, wc, rc, err)

				if nc != tc.nodes || wc != tc.ways || rc != tc.relations {
					t.Errorf("counts = %d/%d/%d, want %d/%d/%d", nc, wc, rc, tc.nodes, tc.ways, tc.relations)
				}

				switch {
				case tc.wantEOF:
					if !errors.Is(err, io.EOF) {
						t.Errorf("expected io.EOF, got %#v", err)
					}
					if errors.Is(err, io.ErrUnexpectedEOF) {
						t.Errorf("clean file must not report ErrUnexpectedEOF: %v", err)
					}
				case tc.wantUEOF:
					if !errors.Is(err, io.ErrUnexpectedEOF) {
						t.Errorf("expected error wrapping io.ErrUnexpectedEOF, got %#v", err)
					}
					if errors.Is(err, io.EOF) && !errors.Is(err, io.ErrUnexpectedEOF) {
						t.Errorf("truncated file must not be classified as plain io.EOF")
					}
				case tc.wantErr:
					if err == nil {
						t.Fatal("expected decoding error, got nil")
					}
					if errors.Is(err, io.EOF) {
						t.Errorf("bad file must not report io.EOF: %v", err)
					}
				}

				rbAssertPipelineStopped(t, d, baseline)
			})
		}
	}
}

// ---------------------------------------------------------------------------
// 4: memory budget for bad files, including declared-size variants.
// ---------------------------------------------------------------------------

func TestRobustMemoryBudget(t *testing.T) {
	hugeRawSize := int32(rbMathMaxInt32)

	mkMaxRawSizeTinyStream := func() []byte {
		pb := &OSMPBF.PrimitiveBlock{Stringtable: &OSMPBF.StringTable{S: []string{""}}}
		raw, _ := proto.Marshal(pb)
		return rbFileWithHeader(rbZlibBlob(raw, &hugeRawSize))
	}

	cases := []struct {
		name string
		data func() []byte
	}{
		{"rawsize-fixture", func() []byte { return rbMustReadFixture(t, "sample-rawsize.pbf") }},
		{"dense-bad-fixture", func() []byte { return rbMustReadFixture(t, "sample-dense-bad.pbf") }},
		{"cut-fixture", func() []byte { return rbMustReadFixture(t, "sample-cut.pbf") }},
		{"huge-datasize-tiny-body", rbMkHugeDatasizeFile},
		{"maxint32-rawsize-tiny-stream", mkMaxRawSizeTinyStream},
	}

	for _, tc := range cases {
		tc := tc
		t.Run(tc.name, func(t *testing.T) {
			data := tc.data()

			runtime.GC()
			var m0 runtime.MemStats
			runtime.ReadMemStats(&m0)

			baseline := runtime.NumGoroutine()
			d, _, err := rbDrain(t, bytes.NewReader(data), 4, false)

			var m1 runtime.MemStats
			runtime.ReadMemStats(&m1)
			alloc := m1.TotalAlloc - m0.TotalAlloc
			t.Logf("%s: cumulative heap alloc %.2f MiB, err=%v", tc.name, float64(alloc)/(1<<20), err)

			if err == nil {
				t.Fatal("expected an error for malformed file")
			}
			if alloc > rbAllocLimitBytes {
				t.Fatalf("cumulative heap allocation %d bytes (%.2f MiB) exceeds 12 MiB limit",
					alloc, float64(alloc)/(1<<20))
			}
			rbAssertPipelineStopped(t, d, baseline)
		})
	}
}

const rbMathMaxInt32 = 1<<31 - 1

// ---------------------------------------------------------------------------
// 3: repeated processing must not accumulate goroutines.
// ---------------------------------------------------------------------------

func TestRobustNoGoroutineAccumulation(t *testing.T) {
	for _, file := range []string{"sample-rawsize.pbf", "sample-dense-bad.pbf", "sample-cut.pbf"} {
		file := file
		t.Run(file, func(t *testing.T) {
			data := rbMustReadFixture(t, file)
			baseline := runtime.NumGoroutine()
			for i := 0; i < 10; i++ {
				d, _, err := rbDrain(t, bytes.NewReader(data), 4, false)
				if err == nil {
					t.Fatalf("iteration %d: expected error", i)
				}
				if errors.Is(err, io.EOF) {
					t.Fatalf("iteration %d: bad file reported plain EOF: %v", i, err)
				}
				rbAssertPipelineStopped(t, d, baseline)
			}
		})
	}
}

// ---------------------------------------------------------------------------
// 1: legal writing styles that must keep working.
// ---------------------------------------------------------------------------

func TestRobustLegalRawBlocksAndFields(t *testing.T) {
	// String table with indices used below (index 0 is the reserved blank).
	st := &OSMPBF.StringTable{S: []string{
		"",            // 0
		"name",        // 1
		"Main St",     // 2
		"addr:street", // 3
		"highway",     // 4
		"residential", // 5
		"role",        // 6
		"outer",       // 7
		"user",        // 8
		"alice",       // 9
	}}
	dateMillis := int64(1300000000) // seconds; date_granularity=1000 -> ms
	pb := &OSMPBF.PrimitiveBlock{
		Stringtable:     st,
		Granularity:     proto.Int32(100),
		DateGranularity: proto.Int32(1000),
		Primitivegroup: []*OSMPBF.PrimitiveGroup{{
			Nodes: []*OSMPBF.Node{{
				Id:   proto.Int64(42),
				Lat:  proto.Int64(515000000), // 51.5 deg at granularity 100
				Lon:  proto.Int64(-11000000), // -1.1 deg
				Keys: []uint32{1, 3},
				Vals: []uint32{2, 2},
				Info: &OSMPBF.Info{
					Version:   proto.Int32(3),
					Timestamp: proto.Int64(dateMillis),
					Uid:       proto.Int32(7),
					UserSid:   proto.Uint32(9),
				},
			}},
			Ways: []*OSMPBF.Way{{
				Id:   proto.Int64(7),
				Keys: []uint32{4},
				Vals: []uint32{5},
				Refs: []int64{100, 5}, // delta -> 100, 105
				Info: &OSMPBF.Info{
					Version: proto.Int32(1),
				},
			}},
			Relations: []*OSMPBF.Relation{{
				Id:       proto.Int64(9),
				Keys:     []uint32{1},
				Vals:     []uint32{2},
				Memids:   []int64{50, 2}, // delta -> 50, 52
				Types:    []OSMPBF.Relation_MemberType{OSMPBF.Relation_NODE, OSMPBF.Relation_WAY},
				RolesSid: []int32{7, 7},
			}},
		}},
	}
	raw, err := proto.Marshal(pb)
	if err != nil {
		t.Fatal(err)
	}
	data := rbFileWithHeader(rbRawBlob(raw))

	baseline := runtime.NumGoroutine()
	d, objects, err := rbDrain(t, bytes.NewReader(data), 2, true)
	if err != io.EOF {
		t.Fatalf("expected clean io.EOF, got %#v", err)
	}
	nc, wc, rc := rbCounts(objects)
	if nc != 1 || wc != 1 || rc != 1 {
		t.Fatalf("counts = %d/%d/%d, want 1/1/1", nc, wc, rc)
	}

	wantNode := &Node{
		ID: 42, Lat: 51.5, Lon: -1.1,
		Tags: map[string]string{"name": "Main St", "addr:street": "Main St"},
		Info: Info{
			Version:   3,
			Timestamp: time.Unix(dateMillis, 0).UTC(),
			Uid:       7,
			User:      "alice",
			Visible:   true, // default when the visible field is absent
		},
	}
	gotNode, ok := objects[0].(*Node)
	if !ok || !rbDeepEqualNode(wantNode, gotNode) {
		t.Errorf("node mismatch\nwant %#v\ngot  %#v", wantNode, objects[0])
	}

	wantWay := &Way{
		ID:      7,
		Tags:    map[string]string{"highway": "residential"},
		NodeIDs: []int64{100, 105},
		// extractInfo always converts the (absent -> 0) timestamp through
		// time.Unix, so a missing timestamp is the Unix epoch, matching the
		// historical decoder behavior.
		Info: Info{Version: 1, Timestamp: time.Unix(0, 0).UTC(), Visible: true},
	}
	gotWay, ok := objects[1].(*Way)
	if !ok || !rbDeepEqualWay(wantWay, gotWay) {
		t.Errorf("way mismatch\nwant %#v\ngot  %#v", wantWay, objects[1])
	}

	wantRel := &Relation{
		ID:   9,
		Tags: map[string]string{"name": "Main St"},
		Members: []Member{
			{ID: 50, Type: NodeType, Role: "outer"},
			{ID: 52, Type: WayType, Role: "outer"},
		},
		Info: Info{Visible: true}, // Info message absent entirely
	}
	gotRel, ok := objects[2].(*Relation)
	if !ok || !rbDeepEqualRelation(wantRel, gotRel) {
		t.Errorf("relation mismatch\nwant %#v\ngot  %#v", wantRel, objects[2])
	}

	h, herr := d.Header()
	if herr != nil || h == nil {
		t.Fatalf("Header() = %v, %v", h, herr)
	}
	if h.WritingProgram != "" || h.BoundingBox != nil {
		t.Errorf("unexpected header from minimal header block: %#v", h)
	}
	rbAssertPipelineStopped(t, d, baseline)
}

func TestRobustLegalHighCompressionBlock(t *testing.T) {
	bigValue := bytes.Repeat([]byte("A"), 200000)
	st := &OSMPBF.StringTable{S: []string{"", "k", string(bigValue)}}
	pb := &OSMPBF.PrimitiveBlock{
		Stringtable: st,
		Primitivegroup: []*OSMPBF.PrimitiveGroup{{
			Nodes: []*OSMPBF.Node{{
				Id:   proto.Int64(1),
				Lat:  proto.Int64(0),
				Lon:  proto.Int64(0),
				Keys: []uint32{1},
				Vals: []uint32{2},
			}},
		}},
	}
	raw, err := proto.Marshal(pb)
	if err != nil {
		t.Fatal(err)
	}
	blob := rbZlibBlob(raw, nil)

	var compressedLen int
	if z, ok := blob.Data.(*OSMPBF.Blob_ZlibData); ok {
		compressedLen = len(z.ZlibData)
	}
	t.Logf("high-ratio block: raw=%d bytes, zlib=%d bytes (ratio %.1fx)",
		len(raw), compressedLen, float64(len(raw))/float64(compressedLen))
	if compressedLen >= len(raw) {
		t.Fatalf("test block is not actually high compression")
	}

	data := rbFileWithHeader(blob)
	baseline := runtime.NumGoroutine()
	d, objects, err := rbDrain(t, bytes.NewReader(data), 1, false)
	if err != io.EOF {
		t.Fatalf("high-compression block failed: %v", err)
	}
	if len(objects) != 1 {
		t.Fatalf("want 1 node, got %d", len(objects))
	}
	n := objects[0].(*Node)
	if got := n.Tags["k"]; len(got) != len(bigValue) || got != string(bigValue) {
		t.Fatalf("large highly-compressed tag value not decoded correctly (len=%d)", len(got))
	}
	rbAssertPipelineStopped(t, d, baseline)
}

func TestRobustLegalPartialDenseMetadataAndHeaderFirst(t *testing.T) {
	// DenseNodes with three tagless nodes and a DenseInfo carrying ONLY the
	// version column; every other metadata column is absent. The header is
	// requested before Start (the decode_test.go usage pattern).
	st := &OSMPBF.StringTable{S: []string{""}}
	pb := &OSMPBF.PrimitiveBlock{
		Stringtable: st,
		Primitivegroup: []*OSMPBF.PrimitiveGroup{{
			Dense: &OSMPBF.DenseNodes{
				Id:        []int64{10, 1, 1}, // delta -> 10, 11, 12
				Lat:       []int64{0, 0, 0},
				Lon:       []int64{0, 0, 0},
				KeysVals:  nil, // all tagless -> empty keys_vals is legal
				Denseinfo: &OSMPBF.DenseInfo{Version: []int32{1, 2, 3}},
			},
		}},
	}
	raw, _ := proto.Marshal(pb)
	data := rbFileWithHeader(rbZlibBlob(raw, nil))

	baseline := runtime.NumGoroutine()
	f := bytes.NewReader(data)
	d := NewDecoder(f)
	h, err := d.Header()
	if err != nil {
		t.Fatalf("Header before Start: %v", err)
	}
	if h == nil || len(h.RequiredFeatures) != 2 {
		t.Fatalf("unexpected header: %#v", h)
	}
	if err := d.Start(4); err != nil {
		t.Fatal(err)
	}
	var nodes []*Node
	for {
		v, err := d.Decode()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatalf("decode: %v", err)
		}
		nodes = append(nodes, v.(*Node))
	}
	if len(nodes) != 3 {
		t.Fatalf("want 3 nodes, got %d", len(nodes))
	}
	for i, wantID := range []int64{10, 11, 12} {
		if nodes[i].ID != wantID {
			t.Errorf("node[%d].ID = %d, want %d", i, nodes[i].ID, wantID)
		}
		if nodes[i].Info.Version != int32(i+1) {
			t.Errorf("node[%d].Version = %d, want %d", i, nodes[i].Info.Version, i+1)
		}
		if !nodes[i].Info.Timestamp.IsZero() || nodes[i].Info.User != "" || !nodes[i].Info.Visible {
			t.Errorf("node[%d] partial metadata decoded wrong: %#v", i, nodes[i].Info)
		}
		if len(nodes[i].Tags) != 0 {
			t.Errorf("node[%d] tags = %#v, want empty", i, nodes[i].Tags)
		}
	}
	rbAssertPipelineStopped(t, d, baseline)
}

func TestRobustBlockOrderingWithWorkers(t *testing.T) {
	var blocks []*OSMPBF.Blob
	for _, id := range []int64{100, 200, 300} {
		pb := &OSMPBF.PrimitiveBlock{
			Stringtable: &OSMPBF.StringTable{S: []string{""}},
			Primitivegroup: []*OSMPBF.PrimitiveGroup{{
				Dense: &OSMPBF.DenseNodes{
					Id:  []int64{id},
					Lat: []int64{0},
					Lon: []int64{0},
				},
			}},
		}
		raw, _ := proto.Marshal(pb)
		blocks = append(blocks, rbRawBlob(raw))
	}
	data := rbFileWithHeader(blocks...)

	baseline := runtime.NumGoroutine()
	d, objects, err := rbDrain(t, bytes.NewReader(data), 4, false)
	if err != io.EOF {
		t.Fatalf("want EOF, got %v", err)
	}
	if len(objects) != 3 {
		t.Fatalf("want 3 objects, got %d", len(objects))
	}
	for i, wantID := range []int64{100, 200, 300} {
		if got := objects[i].(*Node).ID; got != wantID {
			t.Errorf("object %d ID = %d, want %d (block order not preserved)", i, got, wantID)
		}
	}
	rbAssertPipelineStopped(t, d, baseline)
}

func TestRobustConcurrentConsumers(t *testing.T) {
	data := rbMustReadFixture(t, "sample.pbf")
	baseline := runtime.NumGoroutine()
	d := NewDecoder(bytes.NewReader(data))
	if err := d.Start(4); err != nil {
		t.Fatal(err)
	}

	var nc, wc, rc int64
	var wg sync.WaitGroup
	for i := 0; i < 4; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for {
				v, err := d.Decode()
				if err == io.EOF {
					return
				}
				if err != nil {
					t.Errorf("concurrent Decode: %v", err)
					return
				}
				switch v.(type) {
				case *Node:
					atomic.AddInt64(&nc, 1)
				case *Way:
					atomic.AddInt64(&wc, 1)
				case *Relation:
					atomic.AddInt64(&rc, 1)
				}
			}
		}()
	}
	wg.Wait()
	if nc != 2000 || wc != 200 || rc != 20 {
		t.Errorf("concurrent counts = %d/%d/%d, want 2000/200/20", nc, wc, rc)
	}
	rbAssertPipelineStopped(t, d, baseline)
}

// ---------------------------------------------------------------------------
// 2: a battery of internally contradictory / truncated generated files.
// ---------------------------------------------------------------------------

func TestRobustMalformedGeneratedFiles(t *testing.T) {
	st := &OSMPBF.StringTable{S: []string{"", "k", "v", "outer"}}

	mkDense := func(ids, lats, lons []int64, kv []int32, di *OSMPBF.DenseInfo) *OSMPBF.Blob {
		pb := &OSMPBF.PrimitiveBlock{
			Stringtable: st,
			Primitivegroup: []*OSMPBF.PrimitiveGroup{{
				Dense: &OSMPBF.DenseNodes{Id: ids, Lat: lats, Lon: lons, KeysVals: kv, Denseinfo: di},
			}},
		}
		raw, _ := proto.Marshal(pb)
		return rbZlibBlob(raw, nil)
	}

	goodHeader := func() []byte {
		var b rbBuilder
		b.appendBlock("OSMHeader", rbZlibBlob(rbHeaderBlock("OsmSchema-V0.6"), nil))
		return b.bytes()
	}

	// Full valid file that we then cut byte-wise.
	validDataBlock := func() []byte {
		pb := &OSMPBF.PrimitiveBlock{
			Stringtable: &OSMPBF.StringTable{S: []string{""}},
			Primitivegroup: []*OSMPBF.PrimitiveGroup{{
				Dense: &OSMPBF.DenseNodes{Id: []int64{1}, Lat: []int64{1}, Lon: []int64{1}},
			}},
		}
		raw, _ := proto.Marshal(pb)
		return rbFileWithHeader(rbRawBlob(raw))
	}

	// A complete framing whose zlib payload is itself truncated.
	truncatedZlibBlob := func() []byte {
		pb := &OSMPBF.PrimitiveBlock{
			Stringtable: &OSMPBF.StringTable{S: []string{"", rbRepeatString("x", 5000)}},
			Primitivegroup: []*OSMPBF.PrimitiveGroup{{
				Nodes: []*OSMPBF.Node{{Id: proto.Int64(1), Keys: []uint32{1}, Vals: []uint32{1}}},
			}},
		}
		raw, _ := proto.Marshal(pb)
		full := rbZlibBlob(raw, nil)
		z := full.Data.(*OSMPBF.Blob_ZlibData).ZlibData
		cut := append([]byte(nil), z[:len(z)/2]...)
		rs := int32(len(raw))
		b := &OSMPBF.Blob{RawSize: &rs, Data: &OSMPBF.Blob_ZlibData{ZlibData: cut}}
		return rbFileWithHeader(b)
	}

	// Hand-built BlobHeader with a negative datasize.
	negativeDatasize := func() []byte {
		var b rbBuilder
		b.appendBlock("OSMHeader", rbZlibBlob(rbHeaderBlock("OsmSchema-V0.6"), nil))
		h := &OSMPBF.BlobHeader{Type: proto.String("OSMData"), Datasize: proto.Int32(-1)}
		hb, _ := proto.Marshal(h)
		var prefix [4]byte
		binary.BigEndian.PutUint32(prefix[:], uint32(len(hb)))
		b.buf.Write(prefix[:])
		b.buf.Write(hb)
		return b.bytes()
	}

	// First block claims to be OSMData instead of OSMHeader.
	badFirstType := func() []byte {
		var b rbBuilder
		b.appendBlock("OSMData", rbRawBlob([]byte{0x08, 0x01}))
		return b.bytes()
	}

	// Header requires a feature this parser does not implement.
	badFeature := func() []byte {
		var b rbBuilder
		b.appendBlock("OSMHeader", rbZlibBlob(rbHeaderBlock("FuturePBF-Feature"), nil))
		return b.bytes()
	}

	cases := []struct {
		name     string
		data     []byte
		wantUEOF bool
	}{
		{"partial-size-prefix", append(goodHeader(), 0, 0, 0), true},
		{"truncated-blobheader", func() []byte {
			d := goodHeader()
			var p [4]byte
			binary.BigEndian.PutUint32(p[:], 20)
			d = append(d, p[:]...)
			d = append(d, []byte{0x0a, 0x06, 'O', 'S', 'M', 'D', 'a', 't'}...) // 8 header bytes
			return d
		}(), true},
		{"truncated-blob-payload", func() []byte {
			d := validDataBlock()
			return d[:len(d)-10]
		}(), true},
		{"huge-datasize-tiny-body", rbMkHugeDatasizeFile(), true},
		{"negative-datasize", negativeDatasize(), false},
		{"truncated-zlib-stream", truncatedZlibBlob(), false},
		{"dense-column-mismatch", rbFileWithHeader(mkDense([]int64{1, 2, 3}, []int64{1, 2, 3}, []int64{1, 2}, nil, nil)), false},
		{"node-tag-array-mismatch", rbFileWithHeader(func() *OSMPBF.Blob {
			pb := &OSMPBF.PrimitiveBlock{Stringtable: st, Primitivegroup: []*OSMPBF.PrimitiveGroup{{
				Nodes: []*OSMPBF.Node{{Id: proto.Int64(1), Keys: []uint32{1, 2}, Vals: []uint32{1}}},
			}}}
			raw, _ := proto.Marshal(pb)
			return rbZlibBlob(raw, nil)
		}()), false},
		{"tag-string-oob", rbFileWithHeader(func() *OSMPBF.Blob {
			pb := &OSMPBF.PrimitiveBlock{Stringtable: &OSMPBF.StringTable{S: []string{""}}, Primitivegroup: []*OSMPBF.PrimitiveGroup{{
				Nodes: []*OSMPBF.Node{{Id: proto.Int64(1), Keys: []uint32{999}, Vals: []uint32{0}}},
			}}}
			raw, _ := proto.Marshal(pb)
			return rbZlibBlob(raw, nil)
		}()), false},
		{"dense-kv-missing-value", rbFileWithHeader(mkDense([]int64{1}, []int64{1}, []int64{1}, []int32{1}, nil)), false},
		{"dense-kv-missing-terminator", rbFileWithHeader(mkDense([]int64{1}, []int64{1}, []int64{1}, []int32{1, 2}, nil)), false},
		{"denseinfo-column-short", rbFileWithHeader(mkDense([]int64{1, 2, 3}, []int64{1, 2, 3}, []int64{1, 2, 3}, nil,
			&OSMPBF.DenseInfo{Version: []int32{1, 2}})), false},
		{"relation-array-mismatch", rbFileWithHeader(func() *OSMPBF.Blob {
			pb := &OSMPBF.PrimitiveBlock{Stringtable: st, Primitivegroup: []*OSMPBF.PrimitiveGroup{{
				Relations: []*OSMPBF.Relation{{
					Id: proto.Int64(1), Memids: []int64{1, 2}, Types: []OSMPBF.Relation_MemberType{OSMPBF.Relation_NODE},
					RolesSid: []int32{7, 7},
				}},
			}}}
			raw, _ := proto.Marshal(pb)
			return rbZlibBlob(raw, nil)
		}()), false},
		{"relation-bad-member-type", rbFileWithHeader(func() *OSMPBF.Blob {
			pb := &OSMPBF.PrimitiveBlock{Stringtable: st, Primitivegroup: []*OSMPBF.PrimitiveGroup{{
				Relations: []*OSMPBF.Relation{{
					Id: proto.Int64(1), Memids: []int64{1}, Types: []OSMPBF.Relation_MemberType{9}, RolesSid: []int32{7},
				}},
			}}}
			raw, _ := proto.Marshal(pb)
			return rbZlibBlob(raw, nil)
		}()), false},
		{"relation-role-oob", rbFileWithHeader(func() *OSMPBF.Blob {
			pb := &OSMPBF.PrimitiveBlock{Stringtable: st, Primitivegroup: []*OSMPBF.PrimitiveGroup{{
				Relations: []*OSMPBF.Relation{{
					Id: proto.Int64(1), Memids: []int64{1}, Types: []OSMPBF.Relation_MemberType{OSMPBF.Relation_NODE}, RolesSid: []int32{42},
				}},
			}}}
			raw, _ := proto.Marshal(pb)
			return rbZlibBlob(raw, nil)
		}()), false},
		{"relation-role-negative", rbFileWithHeader(func() *OSMPBF.Blob {
			pb := &OSMPBF.PrimitiveBlock{Stringtable: st, Primitivegroup: []*OSMPBF.PrimitiveGroup{{
				Relations: []*OSMPBF.Relation{{
					Id: proto.Int64(1), Memids: []int64{1}, Types: []OSMPBF.Relation_MemberType{OSMPBF.Relation_NODE}, RolesSid: []int32{-1},
				}},
			}}}
			raw, _ := proto.Marshal(pb)
			return rbZlibBlob(raw, nil)
		}()), false},
		{"empty-blob-data", rbFileWithHeader(&OSMPBF.Blob{}), false},
		{"unsupported-lzma", rbFileWithHeader(&OSMPBF.Blob{Data: &OSMPBF.Blob_LzmaData{LzmaData: []byte{1, 2, 3, 4}}}), false},
		{"bad-first-block-type", badFirstType(), false},
		{"unsupported-required-feature", badFeature(), false},
	}

	for _, tc := range cases {
		tc := tc
		t.Run(tc.name, func(t *testing.T) {
			for _, workers := range []int{1, 4} {
				baseline := runtime.NumGoroutine()
				d, _, err := rbDrain(t, bytes.NewReader(tc.data), workers, false)
				if err == nil {
					t.Fatalf("workers=%d: expected error for %s", workers, tc.name)
				}
				if errors.Is(err, io.EOF) {
					t.Fatalf("workers=%d: malformed file returned io.EOF: %v", workers, err)
				}
				if tc.wantUEOF && !errors.Is(err, io.ErrUnexpectedEOF) {
					t.Errorf("workers=%d: expected ErrUnexpectedEOF wrapping, got %#v", workers, err)
				}
				if !tc.wantUEOF && errors.Is(err, io.ErrUnexpectedEOF) {
					// Some corruption paths (e.g. truncated zlib) may legitimately
					// surface ErrUnexpectedEOF; only flag if the case is a pure
					// structural contradiction that should be another error.
					t.Logf("workers=%d: case %s surfaced ErrUnexpectedEOF: %v", workers, tc.name, err)
				}
				rbAssertPipelineStopped(t, d, baseline)
			}
		})
	}
}

// rbMkHugeDatasizeFile builds a file whose OSMData BlobHeader declares a
// 20 MiB Blob but whose body is a few bytes, to prove declared sizes never
// drive large allocations.
func rbMkHugeDatasizeFile() []byte {
	var b rbBuilder
	b.appendBlock("OSMHeader", rbZlibBlob(rbHeaderBlock("OsmSchema-V0.6"), nil))
	header := &OSMPBF.BlobHeader{Type: proto.String("OSMData"), Datasize: proto.Int32(20 << 20)}
	hb, _ := proto.Marshal(header)
	var prefix [4]byte
	binary.BigEndian.PutUint32(prefix[:], uint32(len(hb)))
	b.buf.Write(prefix[:])
	b.buf.Write(hb)
	b.buf.Write([]byte{0x0a, 0x03, 1, 2, 3})
	return b.bytes()
}

func rbRepeatString(s string, n int) string {
	return string(bytes.Repeat([]byte(s), n))
}

// ---------------------------------------------------------------------------
// Deep-equal helpers for the expected decoded structs.
// ---------------------------------------------------------------------------

func rbDeepEqualNode(want, got *Node) bool {
	if want.ID != got.ID || want.Lat != got.Lat || want.Lon != got.Lon {
		return false
	}
	if !rbEqualStringMaps(want.Tags, got.Tags) {
		return false
	}
	return rbEqualInfo(want.Info, got.Info)
}

func rbDeepEqualWay(want, got *Way) bool {
	if want.ID != got.ID || !rbEqualStringMaps(want.Tags, got.Tags) {
		return false
	}
	if len(want.NodeIDs) != len(got.NodeIDs) {
		return false
	}
	for i := range want.NodeIDs {
		if want.NodeIDs[i] != got.NodeIDs[i] {
			return false
		}
	}
	return rbEqualInfo(want.Info, got.Info)
}

func rbDeepEqualRelation(want, got *Relation) bool {
	if want.ID != got.ID || !rbEqualStringMaps(want.Tags, got.Tags) {
		return false
	}
	if len(want.Members) != len(got.Members) {
		return false
	}
	for i := range want.Members {
		if want.Members[i] != got.Members[i] {
			return false
		}
	}
	return rbEqualInfo(want.Info, got.Info)
}

func rbEqualStringMaps(a, b map[string]string) bool {
	if len(a) != len(b) {
		return false
	}
	for k, v := range a {
		if b[k] != v {
			return false
		}
	}
	return true
}

func rbEqualInfo(a, b Info) bool {
	return a.Version == b.Version &&
		a.Uid == b.Uid &&
		a.Changeset == b.Changeset &&
		a.User == b.User &&
		a.Visible == b.Visible &&
		a.Timestamp.Equal(b.Timestamp)
}
