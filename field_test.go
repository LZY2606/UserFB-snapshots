package id3v2

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sort"
	"testing"
)

// oneByteReader hands out exactly one byte per Read, the worst case for a
// parser that assumes whole records arrive in one Read call.
type oneByteReader struct{ b []byte }

func (r *oneByteReader) Read(p []byte) (int, error) {
	if len(r.b) == 0 {
		return 0, io.EOF
	}
	if len(p) == 0 {
		return 0, nil
	}
	p[0] = r.b[0]
	r.b = r.b[1:]
	return 1, nil
}

// frameDigest is a canonical, content-based description of every parsed
// frame. Two parses of the same file must produce identical digests no
// matter how the bytes were delivered.
type frameDigest struct {
	id     string
	detail string
}

func digestFrames(tag *Tag) []frameDigest {
	var out []frameDigest
	for id, fs := range tag.AllFrames() {
		for _, f := range fs {
			switch v := f.(type) {
			case TextFrame:
				out = append(out, frameDigest{id, "text:" + v.Text})
			case PictureFrame:
				sum := sha256.Sum256(v.Picture)
				out = append(out, frameDigest{id, fmt.Sprintf(
					"pic:%d:%s:%d:%s:%s", v.Encoding.Key, v.MimeType, v.PictureType,
					v.Description, hex.EncodeToString(sum[:]))})
			case UnknownFrame:
				sum := sha256.Sum256(v.Body)
				out = append(out, frameDigest{id: id, detail: "unk:" + hex.EncodeToString(sum[:])})
			default:
				out = append(out, frameDigest{id: id, detail: fmt.Sprintf("%T", f)})
			}
		}
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].id != out[j].id {
			return out[i].id < out[j].id
		}
		return out[i].detail < out[j].detail
	})
	return out
}

func equalDigests(a, b []frameDigest) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

// TestFieldSamplesAcrossReaders parses every public sample through the
// three supported delivery paths and requires identical frames and
// identical errors from each.
func TestFieldSamplesAcrossReaders(t *testing.T) {
	dir := "testdata/field"
	entries, err := parseFieldExpectations(filepath.Join(dir, "expected.json"))
	if err != nil {
		t.Fatal(err)
	}

	for _, e := range entries {
		e := e
		t.Run(e.file, func(t *testing.T) {
			path := filepath.Join(dir, e.file)
			data, err := os.ReadFile(path)
			if err != nil {
				t.Fatal(err)
			}

			fileTag, fileErr := Open(path, Options{Parse: true})
			memTag, memErr := ParseReader(bytes.NewReader(data), Options{Parse: true})
			streamTag, streamErr := ParseReader(&oneByteReader{b: append([]byte(nil), data...)}, Options{Parse: true})

			if fileTag != nil {
				defer fileTag.Close()
			}

			// Errors must agree across all three modes and satisfy the
			// documented errors.Is contract.
			if e.wantErr != nil {
				for name, got := range map[string]error{
					"file": fileErr, "mem": memErr, "stream": streamErr,
				} {
					if !errors.Is(got, e.wantErr) {
						t.Fatalf("%s: %s mode want error %v, got %v", e.file, name, e.wantErr, got)
					}
				}
				return
			}
			for name, got := range map[string]error{
				"file": fileErr, "mem": memErr, "stream": streamErr,
			} {
				if got != nil {
					t.Fatalf("%s: %s mode unexpected error %v", e.file, name, got)
				}
			}

			base := digestFrames(fileTag)
			if got := digestFrames(memTag); !equalDigests(base, got) {
				t.Fatalf("%s: bytes.Reader parse differs from file parse\nfile=%v\nmem =%v", e.file, base, got)
			}
			if got := digestFrames(streamTag); !equalDigests(base, got) {
				t.Fatalf("%s: 1-byte stream parse differs from file parse\nfile=%v\nstrm=%v", e.file, base, got)
			}
		})
	}
}
