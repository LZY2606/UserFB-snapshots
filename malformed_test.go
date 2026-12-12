package rpm

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"testing"
	"time"
)

// chunkReader returns data in fixed-size chunks. When eofWithData is set, the
// final chunk is returned together with io.EOF, as a network stream may do.
type chunkReader struct {
	data        []byte
	off         int
	limit       int
	eofWithData bool
}

func (r *chunkReader) Read(p []byte) (int, error) {
	if r.off >= len(r.data) {
		return 0, io.EOF
	}
	if len(p) > r.limit {
		p = p[:r.limit]
	}
	n := copy(p, r.data[r.off:])
	r.off += n
	if r.off >= len(r.data) && r.eofWithData {
		return n, io.EOF
	}
	return n, nil
}

// exercisePackage calls every public accessor that decodes package metadata.
func exercisePackage(p *Package) {
	p.Name()
	p.Version()
	p.Release()
	p.Epoch()
	_ = p.String()
	p.Summary()
	p.Description()
	p.BuildTime()
	p.BuildHost()
	p.InstallTime()
	p.Size()
	p.ArchiveSize()
	p.Distribution()
	p.Vendor()
	p.GIFImage()
	p.XPMImage()
	p.License()
	p.Packager()
	p.Groups()
	p.ChangeLog()
	p.Source()
	p.Patch()
	p.URL()
	p.OperatingSystem()
	p.Architecture()
	p.PreInstallScript()
	p.PostInstallScript()
	p.PreUninstallScript()
	p.PostUninstallScript()
	p.OldFilenames()
	p.Icon()
	p.SourceRPM()
	p.RPMVersion()
	p.Platform()
	p.PayloadFormat()
	p.PayloadCompression()
	p.GPGSignature()
	p.HeaderRange()
	p.Requires()
	p.Provides()
	p.Conflicts()
	p.Obsoletes()
	p.Suggests()
	p.Enhances()
	p.Recommends()
	p.Supplements()
	p.Files()
	for _, tag := range p.Signature.Tags {
		_ = tag.String()
		_ = tag.StringSlice()
		_ = tag.Int64()
		_ = tag.Int64Slice()
		_ = tag.Bytes()
	}
	for _, tag := range p.Header.Tags {
		_ = tag.String()
		_ = tag.StringSlice()
		_ = tag.Int64()
		_ = tag.Int64Slice()
		_ = tag.Bytes()
	}
}

// TestMalformedPackagesDoNotPanic ensures that parsing and exercising a
// malformed package never panics and stays within the resource budget of
// 48 MiB of allocation and 150 ms of CPU time.
func TestMalformedPackagesDoNotPanic(t *testing.T) {
	files, err := filepath.Glob("testdata/malformed/*.rpm")
	if err != nil {
		t.Fatal(err)
	}
	if len(files) == 0 {
		t.Fatal("no malformed test packages found")
	}
	for _, name := range files {
		data, err := os.ReadFile(name)
		if err != nil {
			t.Fatalf("%s: %v", name, err)
		}
		t.Run(filepath.Base(name), func(t *testing.T) {
			var before, after runtime.MemStats
			runtime.GC()
			runtime.ReadMemStats(&before)
			start := time.Now()

			p, err := Read(bytes.NewReader(data))
			if err == nil {
				exercisePackage(p)
			}

			elapsed := time.Since(start)
			runtime.ReadMemStats(&after)
			if alloc := after.TotalAlloc - before.TotalAlloc; alloc > 48<<20 {
				t.Errorf("allocated %d MiB, want <= 48 MiB", alloc>>20)
			}
			if elapsed > 150*time.Millisecond {
				t.Errorf("took %v, want <= 150ms", elapsed)
			}
		})
	}
}

// TestMalformedErrors checks that the specific structural defects in the
// captured malformed packages are rejected.
func TestMalformedErrors(t *testing.T) {
	tests := []struct {
		file    string
		wantErr bool
	}{
		{"alias-sizes.rpm", true},     // tags alias the same store bytes
		{"main-magic.rpm", true},      // corrupt main header magic
		{"modes-count.rpm", true},     // value count beyond the store
		{"ok-synth.rpm", false},       // valid
		{"requires-short.rpm", false}, // inconsistent (but not structural) arrays
		{"trailing-array.rpm", true},  // string runs past the store
	}
	for _, test := range tests {
		data, err := os.ReadFile(filepath.Join("testdata/malformed", test.file))
		if err != nil {
			t.Fatalf("%s: %v", test.file, err)
		}
		p, err := Read(bytes.NewReader(data))
		if test.wantErr {
			if err == nil {
				t.Errorf("%s: expected an error, got nil", test.file)
			}
			continue
		}
		if err != nil {
			t.Errorf("%s: unexpected error: %v", test.file, err)
			continue
		}
		// A successfully read package must support every accessor.
		exercisePackage(p)
	}
}

// TestReadBadLeadMagic verifies that a corrupt lead magic still yields
// ErrNotRPMFile.
func TestReadBadLeadMagic(t *testing.T) {
	data, err := os.ReadFile("testdata/epel-release-7-5.noarch.rpm")
	if err != nil {
		t.Fatal(err)
	}
	data[0] = 0
	if _, err := Read(bytes.NewReader(data)); !errors.Is(err, ErrNotRPMFile) {
		t.Fatalf("got %v, want ErrNotRPMFile", err)
	}
}

// TestReadStructuralDefects verifies that structurally invalid headers are
// rejected rather than read as normal packages.
func TestReadStructuralDefects(t *testing.T) {
	base, err := os.ReadFile("testdata/epel-release-7-5.noarch.rpm")
	if err != nil {
		t.Fatal(err)
	}

	tests := []struct {
		name   string
		mutate func([]byte) []byte
	}{
		{"truncated", func(b []byte) []byte { return b[:len(b)/3] }},
		{"bad main magic", func(b []byte) []byte {
			// The main header begins after the 96 byte lead, the signature
			// index and the signature store. Locate it by scanning for the
			// header magic after the signature header.
			off := 96
			ic := int(binary.BigEndian.Uint32(b[off+8:]))
			sz := int(binary.BigEndian.Uint32(b[off+12:]))
			off += 16 + ic*16 + sz + (8-sz%8)%8
			b[off+2] = 0
			return b
		}},
		{"unknown type", func(b []byte) []byte {
			off := 96 + 16
			b[off+7] = 99 // first signature index type
			return b
		}},
	}
	for _, test := range tests {
		data := test.mutate(append([]byte(nil), base...))
		if _, err := Read(bytes.NewReader(data)); err == nil {
			t.Errorf("%s: expected an error, got nil", test.name)
		}
	}
}

// TestValidPackagesStreamEquivalence verifies that reading a valid package from
// a stream produces exactly the same result as reading it from a contiguous
// buffer, regardless of how the input is chunked.
func TestValidPackagesStreamEquivalence(t *testing.T) {
	files, err := filepath.Glob("testdata/*.rpm")
	if err != nil {
		t.Fatal(err)
	}
	if len(files) == 0 {
		t.Fatal("no test packages found")
	}
	for _, name := range files {
		data, err := os.ReadFile(name)
		if err != nil {
			t.Fatalf("%s: %v", name, err)
		}
		wantReader := bytes.NewReader(data)
		want, err := Read(wantReader)
		if err != nil {
			t.Fatalf("%s: %v", name, err)
		}
		wantOffset := len(data) - wantReader.Len()
		wantTags := headerValues(&want.Header)
		wantSigTags := headerValues(&want.Signature)
		wantSize, wantSigSize := want.Header.Size, want.Signature.Size
		wantName := want.Name()
		wantFiles := len(want.Files())
		wantRequires := len(want.Requires())

		for _, limit := range []int{1, 2, 3, 7, 16, 512, 4096, 1 << 20} {
			for _, eofWithData := range []bool{false, true} {
				r := &chunkReader{data: data, limit: limit, eofWithData: eofWithData}
				got, err := Read(r)
				if err != nil {
					t.Fatalf("%s chunk=%d eof=%v: %v", name, limit, eofWithData, err)
				}
				if got.Header.Size != wantSize || got.Signature.Size != wantSigSize {
					t.Fatalf("%s chunk=%d eof=%v: header sizes differ", name, limit, eofWithData)
				}
				if got.Name() != wantName || len(got.Files()) != wantFiles || len(got.Requires()) != wantRequires {
					t.Fatalf("%s chunk=%d eof=%v: accessor results differ", name, limit, eofWithData)
				}
				if !equalValues(headerValues(&got.Header), wantTags) {
					t.Fatalf("%s chunk=%d eof=%v: header tag values differ", name, limit, eofWithData)
				}
				if !equalValues(headerValues(&got.Signature), wantSigTags) {
					t.Fatalf("%s chunk=%d eof=%v: signature tag values differ", name, limit, eofWithData)
				}
				if r.off != wantOffset {
					t.Fatalf("%s chunk=%d eof=%v: reader stopped at %d, want %d", name, limit, eofWithData, r.off, wantOffset)
				}
			}
		}
	}
}

// headerValues flattens a header to a map of tag ID to decoded value for
// comparison.
func headerValues(h *Header) map[int]interface{} {
	m := make(map[int]interface{}, len(h.Tags))
	for id, tag := range h.Tags {
		m[id] = tag.Value
	}
	return m
}

func equalValues(a, b map[int]interface{}) bool {
	if len(a) != len(b) {
		return false
	}
	for id, av := range a {
		bv, ok := b[id]
		if !ok {
			return false
		}
		if !equalValue(av, bv) {
			return false
		}
	}
	return true
}

func equalValue(a, b interface{}) bool {
	switch av := a.(type) {
	case []byte:
		bv, ok := b.([]byte)
		return ok && bytes.Equal(av, bv)
	case []int64:
		bv, ok := b.([]int64)
		if !ok || len(av) != len(bv) {
			return false
		}
		for i := range av {
			if av[i] != bv[i] {
				return false
			}
		}
		return true
	case []string:
		bv, ok := b.([]string)
		if !ok || len(av) != len(bv) {
			return false
		}
		for i := range av {
			if av[i] != bv[i] {
				return false
			}
		}
		return true
	case nil:
		return b == nil
	}
	return false
}
