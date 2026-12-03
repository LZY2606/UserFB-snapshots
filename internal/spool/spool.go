// Package spool implements the ciphertext-spooling two-pass decryption
// shared by the web handler and the CLI. Uploaded ciphertext is first copied
// into a temp file (the spool), then the whole container is authenticated in
// pass 1 before a single plaintext byte is written to the destination.
//
// On any failure the spool is removed and every decoder intermediate state is
// discarded; on success the spool is removed as soon as streaming finishes.
package spool

import (
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"

	"secbox/internal/container"
)

// Dir is where spool files are created. It defaults to the OS temp directory
// and can be overridden (for example by tests) to a dedicated empty folder.
var Dir = ""

func spoolDir() string {
	if Dir != "" {
		return Dir
	}
	return os.TempDir()
}

// VerifyAndDecrypt copies ciphertext from src into a fresh spool file, runs
// the full two-pass decoder, and streams plaintext into dst only after pass 1
// succeeds. It returns the authenticated chunk count and total size. The
// spool file never survives the call, success or failure.
func VerifyAndDecrypt(key []byte, src io.Reader, dst io.Writer) (chunks, total uint64, err error) {
	dir := spoolDir()
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return 0, 0, fmt.Errorf("spool: %w", err)
	}
	spool, err := os.CreateTemp(dir, "secbox-spool-*.bin")
	if err != nil {
		return 0, 0, fmt.Errorf("spool: %w", err)
	}
	spoolPath := spool.Name()
	cleanup := func() {
		spool.Close()
		os.Remove(spoolPath)
	}

	if _, err := io.Copy(spool, src); err != nil {
		cleanup()
		return 0, 0, fmt.Errorf("spool: %w", err)
	}
	if _, err := spool.Seek(0, io.SeekStart); err != nil {
		cleanup()
		return 0, 0, fmt.Errorf("spool: %w", err)
	}

	// Pass 1: nothing has been written to dst yet.
	d, err := container.NewDecoder(spool, key)
	if err != nil {
		cleanup()
		if errors.Is(err, container.ErrAuth) {
			return 0, 0, container.ErrAuth
		}
		return 0, 0, fmt.Errorf("spool: %w", err)
	}

	// Pass 2: at most one plaintext chunk is held at a time.
	for {
		pt, nextErr := d.Next()
		if nextErr == io.EOF {
			break
		}
		if nextErr != nil {
			cleanup()
			return 0, 0, container.ErrAuth
		}
		if _, err := dst.Write(pt); err != nil {
			cleanup()
			return 0, 0, fmt.Errorf("spool: %w", err)
		}
	}
	chunks, total = d.ChunkCount(), d.TotalSize()
	cleanup()
	return chunks, total, nil
}

// Remaining returns the names of spool files still present in the spool
// directory. A correct run always leaves it empty.
func Remaining() ([]string, error) {
	entries, err := os.ReadDir(spoolDir())
	if err != nil {
		return nil, err
	}
	var left []string
	for _, e := range entries {
		if !e.IsDir() && matchesSpoolName(e.Name()) {
			left = append(left, e.Name())
		}
	}
	return left, nil
}

func matchesSpoolName(name string) bool {
	matched, err := filepath.Match("secbox-spool-*.bin", name)
	return err == nil && matched
}
