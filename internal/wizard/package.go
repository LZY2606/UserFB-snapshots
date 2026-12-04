package wizard

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
)

// LoadPackage reads <dir>/manifest.json and verifies every source file's
// SHA-256 against the manifest. The package is purely local material.
func LoadPackage(dir string) (*PackageManifest, error) {
	if dir == "" {
		return nil, errors.New("package directory is empty")
	}
	manifestPath := filepath.Join(dir, "manifest.json")
	raw, err := os.ReadFile(manifestPath)
	if err != nil {
		return nil, fmt.Errorf("read package manifest: %w", err)
	}
	var m PackageManifest
	if err := json.Unmarshal(raw, &m); err != nil {
		return nil, fmt.Errorf("parse package manifest: %w", err)
	}
	if m.Schema != PackageManifestSchema {
		return nil, fmt.Errorf("unsupported package schema %q (want %s)", m.Schema, PackageManifestSchema)
	}
	if m.Name == "" || len(m.Files) == 0 {
		return nil, errors.New("package manifest requires name and at least one file")
	}
	for i := range m.Files {
		f := &m.Files[i]
		if f.Path == "" || f.Target == "" {
			return nil, fmt.Errorf("package file #%d missing path/target", i)
		}
		src, err := SafeJoin(dir, f.Path)
		if err != nil {
			return nil, fmt.Errorf("package entry %s: %w", f.ID, err)
		}
		info, err := os.Lstat(src)
		if err != nil {
			return nil, fmt.Errorf("package source %s: %w", f.Path, err)
		}
		if !info.Mode().IsRegular() {
			return nil, fmt.Errorf("package source %s is not a regular file", f.Path)
		}
		sum, err := SHA256File(src)
		if err != nil {
			return nil, fmt.Errorf("hash package source %s: %w", f.Path, err)
		}
		if f.SHA256 != "" && !equalHex(sum, f.SHA256) {
			return nil, fmt.Errorf("package integrity mismatch for %s: manifest=%s actual=%s", f.Path, f.SHA256, sum)
		}
		if _, err := parseMode(f.Mode); err != nil {
			return nil, fmt.Errorf("package entry %s: %w", f.ID, err)
		}
		if f.Kind == "" {
			f.Kind = "file"
		}
	}
	return &m, nil
}

func equalHex(a, b string) bool {
	return len(a) == len(b) && lowerHex(a) == lowerHex(b)
}

func lowerHex(s string) string {
	b := []byte(s)
	for i := range b {
		if b[i] >= 'A' && b[i] <= 'F' {
			b[i] += 'a' - 'A'
		}
	}
	return string(b)
}
