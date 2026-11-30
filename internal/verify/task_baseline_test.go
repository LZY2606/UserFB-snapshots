package verify

import (
	"bytes"
	"compress/gzip"
	"fmt"
	"io"
	"strings"
	"testing"

	gcrgzip "github.com/google/go-containerregistry/internal/gzip"
	v1 "github.com/google/go-containerregistry/pkg/v1"
)

func TestTaskBaselineLayerIdentities(t *testing.T) {
	const body = "example immutable layer"
	diff, decodedSize, err := v1.SHA256(strings.NewReader(body))
	if err != nil || decodedSize != int64(len(body)) {
		t.Fatalf("hash uncompressed fixture: bytes=%d err=%v", decodedSize, err)
	}
	cfg, err := v1.ParseConfigFile(strings.NewReader(fmt.Sprintf(
		`{"rootfs":{"type":"layers","diff_ids":[%q]}}`, diff.String())))
	if err != nil || len(cfg.RootFS.DiffIDs) != 1 || cfg.RootFS.DiffIDs[0] != diff {
		t.Fatalf("parse root filesystem configuration: config=%+v err=%v", cfg, err)
	}

	var encoded bytes.Buffer
	writer := gzip.NewWriter(&encoded)
	if _, err := io.WriteString(writer, body); err != nil {
		t.Fatal(err)
	}
	if err := writer.Close(); err != nil {
		t.Fatal(err)
	}
	encodedHash, size, err := v1.SHA256(bytes.NewReader(encoded.Bytes()))
	if err != nil || encodedHash == diff || size != int64(encoded.Len()) {
		t.Fatalf("hash encoded fixture: bytes=%d err=%v", size, err)
	}
	checked, err := ReadCloser(io.NopCloser(bytes.NewReader(encoded.Bytes())), size, encodedHash)
	if err != nil {
		t.Fatal(err)
	}
	uncompressed, err := gcrgzip.UnzipReadCloser(checked)
	if err != nil {
		checked.Close()
		t.Fatal(err)
	}
	got, bytesRead, readErr := v1.SHA256(uncompressed)
	closeErr := uncompressed.Close()
	if readErr != nil || closeErr != nil || got != cfg.RootFS.DiffIDs[0] || bytesRead != decodedSize {
		t.Fatalf("check separate identities: read=%v close=%v digest=%v size=%d", readErr, closeErr, got, bytesRead)
	}
	t.Log("OCI_BASELINE encoded SHA-256 differs from verified RootFS DiffID")
}
