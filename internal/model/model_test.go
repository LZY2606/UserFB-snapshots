package model

import (
	"os"
	"path/filepath"
	"testing"
)

func TestComputeParityGroups(t *testing.T) {
	cases := []struct {
		data   uint16
		parity uint8
	}{
		{0x0000, 0x0},
		{0x0001, 0x1},
		{0x00FF, 0x0},
		{0xFFFF, 0x0},
		{0x000F, 0x0}, // 1111 -> even
		{0x0007, 0x1}, // 0111 -> odd
		{0xF000, 0x0}, // each nibble 1111
		{0x8000, 0x8},
	}
	for _, tc := range cases {
		if got := ComputeParity(tc.data); got != tc.parity {
			t.Errorf("ComputeParity(%04X) = %X, want %X", tc.data, got, tc.parity)
		}
	}
}

func TestParityOK(t *testing.T) {
	if !ParityOK(Bank{Data: 0x0007, Parity: 0x1}) {
		t.Fatal("bank with matching parity should be OK")
	}
	if ParityOK(Bank{Data: 0x0007, Parity: 0x0}) {
		t.Fatal("bank with mismatched parity should not be OK")
	}
}

func TestBurnableAndConflicts(t *testing.T) {
	if !Burnable(0xFFFF, 0x0001) {
		t.Fatal("0xFFFF can burn to 0x0001")
	}
	if Burnable(0xFFFD, 0x0002) {
		t.Fatal("0xFFFD cannot burn to 0x0002")
	}
	if got := ConflictBits(0xFFFD, 0x0002); len(got) != 1 || got[0] != 1 {
		t.Fatalf("ConflictBits = %v, want [1]", got)
	}
	if got := BurnBits(0xFFFF, 0xFFFE); len(got) != 1 || got[0] != 0 {
		t.Fatalf("BurnBits = %v, want [0]", got)
	}
}

func TestActiveBank(t *testing.T) {
	var img Image
	for i := range img.Banks {
		img.Banks[i] = Bank{Data: 0xFFFF, Parity: 0xF, Commit: 1}
	}
	if got := img.ActiveBank(); got != -1 {
		t.Fatalf("blank image active = %d, want -1", got)
	}
	img.Banks[0] = Bank{Data: 0x0000, Parity: 0x0, Commit: 0}
	img.Banks[3] = Bank{Data: 0x0100, Parity: 0x0, Commit: 0}
	if got := img.ActiveBank(); got != 3 {
		t.Fatalf("active = %d, want 3", got)
	}
	// A committed bank must be commit == 0; commit == 1 above it is not active.
	img.Banks[5] = Bank{Data: 0x0200, Parity: 0x0, Commit: 1}
	if got := img.ActiveBank(); got != 3 {
		t.Fatalf("active = %d, want 3", got)
	}
}

func TestParseRejectsMalformedImages(t *testing.T) {
	valid := `{"banks":[{"data":0,"parity":0,"commit":0},{"data":65535,"parity":15,"commit":1},{"data":65535,"parity":15,"commit":1},{"data":65535,"parity":15,"commit":1},{"data":65535,"parity":15,"commit":1},{"data":65535,"parity":15,"commit":1},{"data":65535,"parity":15,"commit":1},{"data":65535,"parity":15,"commit":1}]}`
	if _, err := Parse([]byte(valid)); err != nil {
		t.Fatalf("valid image rejected: %v", err)
	}
	bads := []string{
		`{"banks":[]}`,
		`{"banks":[{"data":0,"parity":16,"commit":0}]}`,
		`{"banks":[{"data":0,"parity":0,"commit":2}]}`,
		`{"banks":[{"data":70000,"parity":0,"commit":0}]}`,
		`{"banks":[],"extra":true}`,
	}
	for _, bad := range bads {
		if _, err := Parse([]byte(bad)); err == nil {
			t.Errorf("expected malformed image to be rejected: %s", bad)
		}
	}
}

func TestSaveIsCanonicalAndAtomic(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "image.json")
	var img Image
	for i := range img.Banks {
		img.Banks[i] = Bank{Data: uint16(i), Parity: ComputeParity(uint16(i)), Commit: 0}
	}
	if err := Save(path, img); err != nil {
		t.Fatal(err)
	}
	loaded, err := Load(path)
	if err != nil {
		t.Fatal(err)
	}
	if loaded != img {
		t.Fatalf("round trip mismatch: %+v", loaded)
	}
	if loaded.Digest() != img.Digest() {
		t.Fatal("digest changed after round trip")
	}
	// No temp files left behind.
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Fatal(err)
	}
	if len(entries) != 1 {
		t.Fatalf("leftover temp files: %v", entries)
	}
}
