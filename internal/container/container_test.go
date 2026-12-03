package container

import (
	"bytes"
	"crypto/rand"
	"encoding/binary"
	"io"
	"testing"
)

func roundTrip(t *testing.T, plain []byte) ([]byte, []byte) {
	t.Helper()
	key, err := GenerateKey()
	if err != nil {
		t.Fatalf("GenerateKey: %v", err)
	}
	var buf bytes.Buffer
	n, err := Encode(&buf, bytes.NewReader(plain), key)
	if err != nil {
		t.Fatalf("Encode: %v", err)
	}
	wantChunks := uint64(0)
	if len(plain) > 0 {
		wantChunks = uint64((len(plain)-1)/ChunkSize + 1)
	}
	if n != wantChunks {
		t.Fatalf("chunk count = %d, want %d", n, wantChunks)
	}
	return key, buf.Bytes()
}

func decodeAll(t *testing.T, blob, key []byte) []byte {
	t.Helper()
	d, err := NewDecoder(bytes.NewReader(blob), key)
	if err != nil {
		t.Fatalf("NewDecoder: %v", err)
	}
	var out bytes.Buffer
	for {
		pt, err := d.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatalf("Next: %v", err)
		}
		out.Write(pt)
	}
	return out.Bytes()
}

func TestRoundTrip(t *testing.T) {
	sizes := []int{0, 1, ChunkSize - 1, ChunkSize, ChunkSize + 1, 2 * ChunkSize, 3*ChunkSize + 7}
	for _, size := range sizes {
		plain := make([]byte, size)
		if _, err := rand.Read(plain); err != nil {
			t.Fatal(err)
		}
		key, blob := roundTrip(t, plain)
		got := decodeAll(t, blob, key)
		if !bytes.Equal(got, plain) {
			t.Fatalf("size %d: plaintext mismatch", size)
		}
		d, err := NewDecoder(bytes.NewReader(blob), key)
		if err != nil {
			t.Fatalf("NewDecoder size %d: %v", size, err)
		}
		if d.TotalSize() != uint64(size) {
			t.Fatalf("total = %d, want %d", d.TotalSize(), size)
		}
	}
}

// splitRecords returns the raw byte ranges of every record in the container.
type rec struct {
	start int
	end   int
	kind  byte
}

func splitRecords(t *testing.T, blob []byte) []rec {
	t.Helper()
	if string(blob[:len(Magic)]) != Magic {
		t.Fatal("bad magic")
	}
	var recs []rec
	pos := len(Magic)
	for pos < len(blob) {
		start := pos
		pos += NonceSize
		kind := blob[pos]
		pos++
		sealedLen := int(binary.BigEndian.Uint32(blob[pos : pos+4]))
		pos += 4 + sealedLen
		recs = append(recs, rec{start: start, end: pos, kind: kind})
	}
	return recs
}

func TestWrongKey(t *testing.T) {
	plain := bytes.Repeat([]byte("K"), 2*ChunkSize+10)
	_, blob := roundTrip(t, plain)
	other, _ := GenerateKey()
	if _, err := NewDecoder(bytes.NewReader(blob), other); err != ErrAuth {
		t.Fatalf("wrong key: err = %v, want ErrAuth", err)
	}
}

func TestTruncation(t *testing.T) {
	plain := bytes.Repeat([]byte("T"), 2*ChunkSize+10)
	key, blob := roundTrip(t, plain)
	recs := splitRecords(t, blob)

	// Drop the closing manifest: first data records remain individually
	// valid, but the container must be rejected wholesale.
	cut := blob[:recs[len(recs)-1].start]
	if _, err := NewDecoder(bytes.NewReader(cut), key); err != ErrAuth {
		t.Fatalf("missing manifest: err = %v, want ErrAuth", err)
	}

	// Truncate inside the manifest record.
	cut = blob[:recs[len(recs)-1].end-3]
	if _, err := NewDecoder(bytes.NewReader(cut), key); err != ErrAuth {
		t.Fatalf("truncated manifest: err = %v, want ErrAuth", err)
	}

	// Truncate a data record.
	cut = blob[:recs[0].end-5]
	if _, err := NewDecoder(bytes.NewReader(cut), key); err != ErrAuth {
		t.Fatalf("truncated data: err = %v, want ErrAuth", err)
	}
}

func TestReorder(t *testing.T) {
	plain := make([]byte, ChunkSize+5)
	if _, err := rand.Read(plain); err != nil {
		t.Fatal(err)
	}
	key, blob := roundTrip(t, plain)
	recs := splitRecords(t, blob)
	if len(recs) != 3 { // 2 data + manifest
		t.Fatalf("records = %d, want 3", len(recs))
	}
	var out bytes.Buffer
	out.Write(blob[:len(Magic)])
	order := []int{1, 0, 2} // swap the two data chunks
	for _, i := range order {
		out.Write(blob[recs[i].start:recs[i].end])
	}
	if _, err := NewDecoder(bytes.NewReader(out.Bytes()), key); err != ErrAuth {
		t.Fatalf("reorder: err = %v, want ErrAuth", err)
	}
}

func TestDuplicate(t *testing.T) {
	plain := make([]byte, 2*ChunkSize+5)
	if _, err := rand.Read(plain); err != nil {
		t.Fatal(err)
	}
	key, blob := roundTrip(t, plain)
	recs := splitRecords(t, blob)
	var out bytes.Buffer
	out.Write(blob[:len(Magic)])
	out.Write(blob[recs[0].start:recs[0].end]) // chunk 0 twice
	out.Write(blob[recs[0].start:recs[0].end])
	out.Write(blob[recs[1].start:recs[1].end])
	out.Write(blob[recs[2].start:recs[2].end])
	if _, err := NewDecoder(bytes.NewReader(out.Bytes()), key); err != ErrAuth {
		t.Fatalf("duplicate: err = %v, want ErrAuth", err)
	}
}

func TestCrossContainerSplice(t *testing.T) {
	plainA := bytes.Repeat([]byte("A"), ChunkSize+11)
	keyA, blobA := roundTrip(t, plainA)
	plainB := bytes.Repeat([]byte("B"), ChunkSize+22)
	_, blobB := roundTrip(t, plainB)
	recsA := splitRecords(t, blobA)
	recsB := splitRecords(t, blobB)

	// Container A header and first chunk, container B second chunk, A manifest.
	var out bytes.Buffer
	out.Write(blobA[:len(Magic)])
	out.Write(blobA[recsA[0].start:recsA[0].end])
	out.Write(blobB[recsB[1].start:recsB[1].end])
	out.Write(blobA[recsA[2].start:recsA[2].end])
	if _, err := NewDecoder(bytes.NewReader(out.Bytes()), keyA); err != ErrAuth {
		t.Fatalf("cross-container splice: err = %v, want ErrAuth", err)
	}
}

func TestTamperedCiphertext(t *testing.T) {
	plain := bytes.Repeat([]byte("X"), ChunkSize+5)
	key, blob := roundTrip(t, plain)
	recs := splitRecords(t, blob)
	// Flip a byte deep inside the first data record.
	pos := recs[0].start + NonceSize + 1 + 4 + 20
	blob[pos] ^= 0x01
	if _, err := NewDecoder(bytes.NewReader(blob), key); err != ErrAuth {
		t.Fatalf("tampered data: err = %v, want ErrAuth", err)
	}
}

func TestTamperedManifestLength(t *testing.T) {
	plain := bytes.Repeat([]byte("Y"), ChunkSize+5)
	key, blob := roundTrip(t, plain)
	recs := splitRecords(t, blob)
	man := recs[len(recs)-1]
	// Flip a byte inside the sealed manifest plaintext area.
	pos := man.start + NonceSize + 1 + 4
	blob[pos] ^= 0x01
	if _, err := NewDecoder(bytes.NewReader(blob), key); err != ErrAuth {
		t.Fatalf("tampered manifest: err = %v, want ErrAuth", err)
	}
}

func TestEmptyFile(t *testing.T) {
	key, blob := roundTrip(t, []byte{})
	recs := splitRecords(t, blob)
	if len(recs) != 1 || recs[0].kind != kindManifest {
		t.Fatalf("empty container must hold only the manifest, got %d records", len(recs))
	}
	d, err := NewDecoder(bytes.NewReader(blob), key)
	if err != nil {
		t.Fatalf("empty NewDecoder: %v", err)
	}
	if d.ChunkCount() != 0 || d.TotalSize() != 0 {
		t.Fatalf("empty metadata = %d/%d, want 0/0", d.ChunkCount(), d.TotalSize())
	}
	pt, err := d.Next()
	if err != io.EOF || pt != nil {
		t.Fatalf("empty Next = %v, %v; want nil, EOF", pt, err)
	}
}

func TestNonceUniquenessAcrossRecords(t *testing.T) {
	plain := make([]byte, 2*ChunkSize+3)
	_, blob := roundTrip(t, plain)
	recs := splitRecords(t, blob)
	seen := map[string]struct{}{}
	for _, r := range recs {
		n := string(blob[r.start : r.start+NonceSize])
		if _, dup := seen[n]; dup {
			t.Fatal("duplicate nonce in container")
		}
		seen[n] = struct{}{}
	}
}

func TestFailureLeavesNoState(t *testing.T) {
	plain := bytes.Repeat([]byte("S"), ChunkSize+5)
	key, blob := roundTrip(t, plain)
	bad := append([]byte(nil), blob...)
	bad[len(bad)-1] ^= 0xFF // corrupt final tag byte
	d, err := NewDecoder(bytes.NewReader(bad), key)
	if err != ErrAuth {
		t.Fatalf("expected ErrAuth, got %v", err)
	}
	if d != nil {
		if _, err := d.Next(); err != ErrAuth {
			t.Fatalf("Next after failure: err = %v, want ErrAuth", err)
		}
	}
	// A subsequent legitimate import with the same key/reader must work.
	got := decodeAll(t, blob, key)
	if !bytes.Equal(got, plain) {
		t.Fatal("legitimate import after failure was polluted")
	}
}

func TestUniqueKeysPerContainer(t *testing.T) {
	k1, err := GenerateKey()
	if err != nil {
		t.Fatal(err)
	}
	k2, err := GenerateKey()
	if err != nil {
		t.Fatal(err)
	}
	if bytes.Equal(k1, k2) {
		t.Fatal("two generated keys must differ")
	}
	if len(k1) != KeySize {
		t.Fatalf("key size = %d, want %d", len(k1), KeySize)
	}
}
