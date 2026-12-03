package spool

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"

	"secbox/internal/container"
)

func TestVerifyAndDecryptRoundTripAndCleanup(t *testing.T) {
	Dir = t.TempDir()
	key, err := container.GenerateKey()
	if err != nil {
		t.Fatal(err)
	}
	plain := bytes.Repeat([]byte("Z"), 2*container.ChunkSize+13)
	var encrypted bytes.Buffer
	if _, err := container.Encode(&encrypted, bytes.NewReader(plain), key); err != nil {
		t.Fatal(err)
	}

	var out bytes.Buffer
	chunks, total, err := VerifyAndDecrypt(key, bytes.NewReader(encrypted.Bytes()), &out)
	if err != nil {
		t.Fatalf("VerifyAndDecrypt: %v", err)
	}
	if chunks != 3 || total != uint64(len(plain)) {
		t.Fatalf("metadata = %d/%d, want 3/%d", chunks, total, len(plain))
	}
	if !bytes.Equal(out.Bytes(), plain) {
		t.Fatal("plaintext mismatch")
	}
	left, err := Remaining()
	if err != nil {
		t.Fatal(err)
	}
	if len(left) != 0 {
		t.Fatalf("spool files left behind after success: %v", left)
	}
}

func TestVerifyAndDecryptFailureLeavesNoSpoolOrOutput(t *testing.T) {
	Dir = t.TempDir()
	key, err := container.GenerateKey()
	if err != nil {
		t.Fatal(err)
	}
	plain := bytes.Repeat([]byte("Q"), container.ChunkSize+5)
	var encrypted bytes.Buffer
	if _, err := container.Encode(&encrypted, bytes.NewReader(plain), key); err != nil {
		t.Fatal(err)
	}
	// Drop the closing manifest.
	blob := encrypted.Bytes()
	bad := blob[:len(blob)-(container.HeaderLen+container.ManifestLen+container.TagSize)]

	// Destination must never be opened on failure.
	outPath := filepath.Join(t.TempDir(), "must-not-exist.bin")
	out, err := os.Create(outPath)
	if err != nil {
		t.Fatal(err)
	}
	out.Close()
	os.Remove(outPath)

	dst := &failOnWriteWriter{path: outPath, t: t}
	if _, _, err := VerifyAndDecrypt(key, bytes.NewReader(bad), dst); err != container.ErrAuth {
		t.Fatalf("err = %v, want ErrAuth", err)
	}
	if dst.writes != 0 {
		t.Fatal("plaintext destination was written before full verification")
	}
	if _, err := os.Stat(outPath); !os.IsNotExist(err) {
		t.Fatal("plaintext output file must not exist after failure")
	}
	left, err := Remaining()
	if err != nil {
		t.Fatal(err)
	}
	if len(left) != 0 {
		t.Fatalf("spool files left behind after failure: %v", left)
	}
}

type failOnWriteWriter struct {
	path   string
	t      *testing.T
	writes int
}

func (f *failOnWriteWriter) Write(p []byte) (int, error) {
	f.writes++
	f.t.Fatal("no plaintext write is allowed before pass 1 succeeds")
	return 0, nil
}
