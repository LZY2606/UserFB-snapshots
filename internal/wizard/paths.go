package wizard

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"io"
	"os"
	"path/filepath"
	"strings"
)

// ErrOutsideRoot is returned when a requested path escapes the single
// directory the wizard is allowed to touch.
var ErrOutsideRoot = errors.New("wizard: path escapes the allowed install root")

// SafeJoin resolves rel under root and guarantees the result stays within
// root. Absolute paths and ".." traversal are rejected. The root itself is
// expected to be absolute and already cleaned.
func SafeJoin(root, rel string) (string, error) {
	if rel == "" {
		return filepath.Clean(root), nil
	}
	if filepath.IsAbs(rel) {
		return "", ErrOutsideRoot
	}
	// Normalize separators coming from JSON/Windows-style manifests.
	rel = filepath.FromSlash(rel)
	cleanRel := filepath.Clean(rel)
	if cleanRel == "." {
		return filepath.Clean(root), nil
	}
	if cleanRel == ".." || strings.HasPrefix(cleanRel, ".."+string(filepath.Separator)) {
		return "", ErrOutsideRoot
	}
	rootAbs, err := filepath.Abs(filepath.Clean(root))
	if err != nil {
		return "", err
	}
	abs := filepath.Join(rootAbs, cleanRel)
	relToRoot, err := filepath.Rel(rootAbs, abs)
	if err != nil || relToRoot == ".." || strings.HasPrefix(relToRoot, ".."+string(filepath.Separator)) {
		return "", ErrOutsideRoot
	}
	return abs, nil
}

// Within reports whether abs is root or a path beneath root.
func Within(root, abs string) bool {
	rootAbs, err := filepath.Abs(filepath.Clean(root))
	if err != nil {
		return false
	}
	absAbs, err := filepath.Abs(filepath.Clean(abs))
	if err != nil {
		return false
	}
	rel, err := filepath.Rel(rootAbs, absAbs)
	if err != nil {
		return false
	}
	return rel != ".." && !strings.HasPrefix(rel, ".."+string(filepath.Separator))
}

// SHA256Bytes returns the lowercase hex SHA-256 of b.
func SHA256Bytes(b []byte) string {
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])
}

// SHA256File returns the lowercase hex SHA-256 of the file at path.
func SHA256File(path string) (string, error) {
	f, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer f.Close()
	h := sha256.New()
	if _, err := io.Copy(h, f); err != nil {
		return "", err
	}
	return hex.EncodeToString(h.Sum(nil)), nil
}

// copyFileBytes copies src to dst, creating dst with perm and fsyncing it.
// The caller is responsible for atomic rename semantics if needed.
func copyFileBytes(src, dst string, perm os.FileMode) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	out, err := os.OpenFile(dst, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, perm)
	if err != nil {
		return err
	}
	if _, err := io.Copy(out, in); err != nil {
		out.Close()
		return err
	}
	if err := out.Sync(); err != nil {
		out.Close()
		return err
	}
	return out.Close()
}

// dirSize walks dir and returns the sum of regular-file sizes. Nothing is
// followed through symlinks (Lstat-based accounting).
func dirSize(dir string) int64 {
	var total int64
	_ = filepath.WalkDir(dir, func(p string, d os.DirEntry, err error) error {
		if err != nil {
			return nil
		}
		if d.Type().IsRegular() {
			if info, err := d.Info(); err == nil {
				total += info.Size()
			}
		}
		return nil
	})
	return total
}

// safeMode parses an octal mode string such as "0755".
func parseMode(s string) (uint32, error) {
	s = strings.TrimSpace(s)
	if s == "" {
		return 0, nil
	}
	v, err := parseOctal(s)
	if err != nil {
		return 0, err
	}
	return v, nil
}

func parseOctal(s string) (uint32, error) {
	var v uint32
	for _, r := range s {
		if r < '0' || r > '7' {
			return 0, errors.New("invalid octal mode: " + s)
		}
		v = v*8 + uint32(r-'0')
	}
	return v, nil
}
